---
title: RTSP 解封装/解码/渲染示例（128_rtsp_demux_decode_view）设计与定格故障复盘
published: 2026-12-06
description: 用责任链 + 多线程把 RTSP 的 demux、decode、SDL 渲染拆开，并复盘一次"画面定格在第一帧"的跨线程取帧 bug（avcodec_receive_frame 会 unref 入参）
tags: [AI, FFmpeg, SDL2, RTSP, 多线程, 故障复盘]
category: 技术笔记
draft: false
---

# 128_rtsp_demux_decode_view

基于 FFmpeg + SDL2 的 RTSP 直播播放示例：**解封装 → 解码 → 渲染** 三段流水线，用责任链在三个线程间传递数据，并带断线重连。

这个目录同时是一份完整的**故障复盘记录**：曾经出现过"窗口能打开、画面永远停在一帧"的问题，根因不在 SDL / Wayland / XWayland，而在跨线程取帧的契约设计（见 [第三节](#三故障复盘画面定格在第一帧)）。

---

## 一、整体架构

### 数据流

```text
RTSP 服务器
   │  (TCP/UDP, 可断线)
   ▼
┌─────────────┐  AVPacket   ┌─────────────┐  AVFrame   ┌──────────────┐
│  XDemuxTask │ ──────────► │  XDecodeTask│ ─────────► │  XSDL        │
│  解封装线程  │  责任链 Do   │  解码线程    │  单槽 mailbox│ 渲染线程(main)│
└─────────────┘             └─────────────┘            └──────────────┘
       ▲                          ▲                          │
       └────── OnReset / OnParamChanged（事件通道）──────────┘
```

- **数据通道**：`XThread::Next(pkt)` → 下游 `Do(pkt)`，只传 `AVPacket`。
- **事件通道**：`NextReset()` / `NextParam(para)` → 下游 `OnReset()` / `OnParamChanged()`，解决"链上传不了断流/参数变更"的问题。

### 线程模型

| 线程 | 类 | 职责 | 阻塞点 |
| --- | --- | --- | --- |
| 解封装 | `XDemuxTask` | `av_read_frame` 循环、断线重连（指数退避）、把 pkt 推给链 | 阻塞在 `av_read_frame`，由中断回调 + 退出标志唤醒 |
| 解码 | `XDecodeTask` | 从 `XAVPacketList` 取包 → `Send` → `DrainFrames`，维护"最新一帧" | `pkt_list_.Pop(20ms)` 条件变量等待 |
| 渲染 | `main` | `GetFrame()` 取帧 → `DrawFrame()` → `XFreeFrame()`，同时泵 SDL 事件 | `SDL_WaitEventTimeout(1ms)` |

### 关键类职责

| 类 | 职责 | 要点 |
| --- | --- | --- |
| `XThread` | 责任链节点基类 + 线程封装 | `is_exit_` 用 `atomic`；`next_` 用 `atomic<XThread*>`（读路径无锁）；`Stop()` 里区分"自己停自己"用 detach 避免 join 自身 |
| `XDemux` / `XFormat` | 封装 `AVFormatContext` | `Read()` 返回三态；`last_error()` 便于日志定位断线原因 |
| `XDemuxTask` | 解封装线程 + 重连 | 连接超时与读超时分开；EAGAIN 软看门狗；重连成功后广播参数变更 + 重置事件 |
| `XDecode` / `XCodec` | 封装 `AVCodecContext` | `Send()` 返回三态（OK / EAGAIN / ERROR）；`Recv()` **失败时不清空调用者的 frame**（见故障复盘） |
| `XDecodeTask` | 解码线程 + 帧发布 | `frame_` 是"最近成功帧"的发布槽；`need_view_` 表示"有新帧待取" |
| `XAVPacketList` | 有界包队列 | 容量 100；满了按 **GOP** 丢（`DropOneGop`），避免丢出"无参考帧"的花屏；`cv_` 等待替代轮询 |
| `XVideoView` / `XSDL` | 渲染抽象 + SDL 实现 | 统一 `YUV420P / NV12 / RGB24 / RGBA / ARGB / BGRA` 到 SDL 像素格式，由 SDL 负责像素搬运与缩放 |
| `XPara` | 音视频参数的最小载体 | `AVCodecParameters*` + `AVRational*`，用于事件通道跨线程传参 |

---

## 二、几个值得留意的设计决策

1. **责任链只取一次下游快照再调用**
   `Next()` 先 `next_.load()`，出锁后再 `Do()`。原实现是"持锁跑完整条下游链"，下游一慢就顶住上游，且 `std::mutex` 不可重入，链一旦成环立刻自死锁。

2. **三态返回值（`XREAD_*` / `XCODEC_*`）**
   把"暂时没数据（EAGAIN）"和"真断了/真坏了"区分开。不区分就没法写对重连和重发逻辑：`avcodec_send_packet` 的 EAGAIN 意味着"包没吃进去，要稍后重发"，当成错误丢掉就会周期性丢包 → 后续帧失去参考 → 花屏。

3. **帧队列的丢弃单位是 GOP，不是单包**
   队列满时丢到下一个关键帧起点。否则队首那帧没有参考帧，喂给解码器就是绿屏/花屏。

4. **渲染层不碰像素格式转换**
   YUV 直接 `SDL_UpdateYUVTexture`（三个平面 + pitch），RGB 走 `SDL_UpdateTexture`，缩放/letterbox 用 `FitRect()` 自己算目标矩形，交给 `SDL_RenderCopy` 的 GPU 管线完成。

5. **不调用 `SDL_RenderSetLogicalSize`**
   嵌入外部窗口（`SDL_CreateWindowFrom`）时 SDL 收不到宿主窗口的 resize 事件，逻辑分辨率不会跟随；改用 `Scale()` + 每帧 `Present()` 手动算 rect。

6. **退出顺序：先停生产者，再解链，最后停消费者**
   `demux_task.Stop()` → `set_next(nullptr)` → `decode_task.Stop()` → `view->Close()`。反过来会让解封装线程继续往没人消费的队列里灌包，且裸指针责任链在下游销毁后变悬垂指针。

---

## 三、故障复盘：画面定格在第一帧

### 现象

- Wayland 原生、XWayland 下窗口都能正常创建，SDL 渲染器（`opengl`）创建成功；
- 窗口里能看到**一帧正确的视频画面**（letterbox 比例也对），但之后永远不动；
- 解码线程日志持续输出（`@` 表示 `avcodec_receive_frame` 成功），说明**解码一直在工作**。

### 观测手段（可复现）

| 手段 | 做法 | 结论 |
| --- | --- | --- |
| 截图差分 | `grim` 抓同一窗口两次，逐像素比较 | 1.5s 间隔 diff **恒为 0.000**（画面完全静止） |
| 内部计数器 | 在 `GetFrame()` 里统计"因 `need_view_==false` / `frame_==nullptr` / `buf[0]==nullptr` 而失败"的次数 | **`hits=0`**，几乎全部是 `buf[0]==nullptr` |
| 线程状态 | `ps -L` / `/proc/<pid>/task/<tid>/wchan` | 主线程在 `poll` 循环中空转（不是死锁，也不是 SDL present 阻塞） |

关键日志：

```text
[DBG-GETFRAME] calls/s=912 need_view_false=0 noframe=0 nobuf=912 hits=0 w=0 h=0 fmt=-1 buf0=(nil)
[DBG] draw/s=0 null/s=912
```

`frame_` 对象存在（非 null），但 `width/height/format` 是 `0/0/-1`、`buf[0]==nullptr` —— **一个已被清空的空壳**。

还原旧语义后跑 25 秒的定量结果：

```text
[RACE] 5s 内：拿到帧=0 拿不到=2260
[RACE] 5s 内：拿到帧=0 拿不到=2250
[RACE] 5s 内：拿到帧=0 拿不到=2226
[RACE] 5s 内：拿到帧=0 拿不到=2220      ← 11180 次尝试，0 次成功
解码线程 @ 出帧总数：604 帧 / 25 秒      ← 解码完全正常（24fps 准时）
```

### 根因

`avcodec_receive_frame()` 的契约是**覆盖写**：进函数第一件事就是 `av_frame_unref(frame)`。原代码把"跨线程共享的发布帧 `frame_`"直接当成了它的输出参数：

```cpp
// 旧代码（错误）：frame 就是 XDecodeTask::frame_
auto re = avcodec_receive_frame(c_, frame);
```

于是每轮 `DrainFrames()` 都以一次失败的 `Recv` 结束，而这次失败会把 `frame_` 清成空壳：

```cpp
while (!is_exit_) {
  if (!decode_.Recv(frame_)) break;  // ← 取不到帧，但上一帧已被 unref
  need_view_ = true;
}
```

`GetFrame()` 的判定是 `!need_view_ || !frame_ || !frame_->buf[0]`，第三条永远成立 → **永远返回 `nullptr`**。而 `need_view_` 因为提前 return 也没被清掉，形成"**标志说有新帧，实际是空的**"这种不一致状态。

### 时间线

```text
t1  DrainFrames 第1轮: Recv 成功 → frame_=A, need_view_=true      ✅
t2  DrainFrames 第2轮: Recv EAGAIN → av_frame_unref(frame_)        💀 frame_ 变空壳
t3  渲染线程 GetFrame(): need_view_==true 但 buf[0]==nullptr → nullptr
t4  下一包到来，回到 t1 ……（每秒循环 24 次，渲染端永远踩空）
```

屏幕上那一帧来自**启动瞬间**抢到锁的极窄窗口（`DrainFrames` 两次 `Recv` 之间的解锁间隙被渲染线程赢得），属于偶发，不是"偶尔刷新"。

### 修复

把"解码器写哪里"和"渲染端读哪里"拆成两个对象，得到事务语义：**要么成功产出并发布新帧，要么失败且不改变已发布状态**。

```cpp
// xdecode.cpp
bool XDecode::Recv(AVFrame *frame) {
  if (!frame) return false;
  std::unique_lock<std::mutex> lock(mtx_);
  if (!c_) return false;

  // 内部复用的接收帧，只在本函数的锁内被覆盖
  if (!recv_frame_) recv_frame_ = av_frame_alloc();
  if (!recv_frame_) return false;

  auto re = avcodec_receive_frame(c_, recv_frame_);
  if (re != 0) return false;         // ← 失败时不碰调用者的 frame

  if (!c_->hw_device_ctx) {
    av_frame_unref(frame);
    av_frame_move_ref(frame, recv_frame_);   // 软解：搬引用，零拷贝
    return true;
  }

  AVFrame *sw_frame = av_frame_alloc();
  re = av_hwframe_transfer_data(sw_frame, recv_frame_, 0);
  if (re != 0) { PrintErr(re); av_frame_free(&sw_frame); return false; }
  av_frame_unref(frame);
  av_frame_move_ref(frame, sw_frame);        // 硬解：显存转内存后再发布
  av_frame_free(&sw_frame);
  return true;
}
```

同时把 `XCodec` 的析构改为 `virtual`（原 `~XDecode` 无法 `override`），`~XDecode()` 里 `av_frame_free(&recv_frame_)`。

主循环另外两处顺手修正：

```cpp
// 1) 空帧分支恢复 1ms 让出 CPU：原来空 continue 会以近千次/秒抢 mux_ 空转
if (!f) { MSleep(1); continue; }

// 2) 删除退出后阻塞的 getchar()：关窗口 / Ctrl+C 后进程会挂在终端里
```

### 验证结果

| | 修复前 | 修复后 |
| --- | --- | --- |
| `GetFrame` 命中 | 0 / s | **24 / s** |
| `DrawFrame` | 0 / s | **24 / s** |
| `SDL_RenderPresent` | 0 / s | **24 / s**（平均耗时 ~0ms） |
| 两次截图（1.2s 间隔）像素差 | 0.000（完全静止） | mean 33~38，40%+ 像素变化 |
| 退出（关窗口 / SIGTERM） | — | 干净退出，两个线程都正常 `Stop()` |

**结论：不是平台问题。** Wayland 原生与 XWayland 下渲染路径都正常，问题纯粹在解码与渲染之间的取帧契约。

> 注：进程 CPU 仍约 50%，其中主线程约 4.5%，大头是 FFmpeg H.264 帧线程池在 futex 上自旋（16 线程），与渲染循环无关。

---

## 四、为什么本地视频播放没有出现这个问题

同项目的本地播放 demo 不占"跨线程交接"这个前提：

| 条件 | 本地播放（112/118/119/122） | 本项目（128） |
| --- | --- | --- |
| (a) 用了解码器（因此有"先 unref"规则） | ✅ | ✅ |
| (b) 有**跨线程共享**的帧变量 | ❌ 帧是 `main` 的局部变量 / `ReadFile()` 直接返回 | ✅ `XDecodeTask::frame_` 成员 |
| (c) 生产与消费时间上分离（产出 → 留着 → 别人稍后取） | ❌ 解出即画，零距离 | ✅ 解码线程产出、主线程稍后取 |

- 裸 YUV 文件播放走 `XVideoView::ReadFile()`：从文件读像素进 `frame_` 直接返回，**没有解码器**，不存在 `av_frame_unref`。
- 本地 mp4 播放是单线程 inline：`while (de.Recv(frame)) view->DrawFrame(frame);`，失败清空时那一帧早已画完。

**本质是重构时变量的语义悄悄变了**：单线程时代 `frame` 是"临时缓冲，用完即弃"；多线程后它变成"跨线程共享的发布状态，必须留得住"。代码没有任何地方标注这个角色变化，于是"失败就清空"这条原本无害的规则变成了致命副作用。

**所以"本地播放不出问题"不是安全性证明**，只是恰好踩不到。

---

## 五、约定与坑（Checklist）

1. **`avcodec_receive_frame()` / `av_hwframe_transfer_data()` 都是覆盖写**：入口会 `av_frame_unref(dst)`。任何"缓存最近一帧给别的线程取"的设计，都**不能**把缓存帧直接作为它们的输出参数。
2. **`AVFrame` 是引用计数对象**：`av_frame_ref` 只 `++refcount`，不拷贝像素。渲染端"取走并释放"不会破坏解码器状态，也不额外拷贝 1920×1080。
3. **标志位与数据必须原子地一起更新**：`need_view_`（有新帧）和 `frame_->buf[0]`（数据在）是同一件事的两半，不能出现"标志为真而数据为空"。
4. **队列满时按 GOP 丢**，不要丢单包，否则首帧无参考帧 → 花屏。
5. **`Stop()` 后要解链**：责任链是裸指针，下游先销毁就是悬垂指针。
6. **退出顺序**：先停生产者，再解链，最后停消费者。
7. **不要用 `SDL_RenderSetLogicalSize` 处理嵌入窗口**，外部窗口的 resize 事件拿不到。

---

## 六、已知局限与后续路线

### 当前形态：单槽 mailbox（只保最新帧）

- 优点：延迟不累积（网络抖一下不会永久拖后几百毫秒），这是直播的正确取向。
- 代价：渲染端慢一点就丢中间帧，且**没有按 PTS 控速**，显示节奏由 vsync / 轮询决定。

### 什么时候才需要 `XAVFrameList`（帧队列）

| 需求 | 需要帧队列？ |
| --- | --- |
| 直播看画面，卡了能等 / 丢帧无所谓 | ❌ 不用（现状即最优） |
| 按原帧率回放，每帧都要显示 | ✅ 需要 |
| 倍速 / 慢放 / 逐帧 / 拖进度 | ✅ 需要 |
| 录制 / 转推，不允许丢帧 | ✅ 需要 |
| 音视频同步（以音频为主时钟） | ✅ 需要，且必须有时间戳调度 |

若要做，落点：

- 队列类放 `xtools.h`（与 `XAVPacketList` 并列）或独立 `xframe_list.h`；
- 生产在 `XDecodeTask::DrainFrames()`（`Push` 用 `av_frame_move_ref`/`av_frame_ref`，绝不传裸 `frame_`）；
- 消费在 `GetFrame()`（`Pop` / `PopUntil(clock)`）；
- **调度放渲染线程，不放解码线程**；真正的难点是主时钟，不是队列本身：

  ```text
  显示时刻 = base_wall + (pts - base_pts) / speed
  直播场景：pts 落后超过阈值 → 直接跳到"当前应显示的帧"，中间全丢
  ```

- 队列满时丢到下一个关键帧起点。

### 其他

- 硬件加速（`XDecode::initHW`）已实现但默认未启用，`Recv()` 里保留了显存→内存的分支。
- 音频流目前只识别不解码，没有音画同步。
- 断线重连有指数退避（0.5s → 5s 封顶）与 EAGAIN 软看门狗，但重连后没有做"追帧/丢过时帧"，恢复瞬间可能出现一次画面跳变。

---

## 七、编译与运行

```bash
# 依赖：项目自带的 include/lib（XFORMAT_ROOT = ffmpeg_project），SDL2
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j

# 需要先有 RTSP 源（默认 rtsp://127.0.0.1:8554/live）
./build/128_rtsp_demux_decode_view
```

- 代码里依次尝试 `LIVE` / `LIVE_HEVC` / `LIVE_AV1` 三个地址，第一个能打开的就用。
- 关闭窗口或 Ctrl+C 退出；退出时依次停止解封装、解链、停止解码、关闭渲染。
- 想确认渲染后端，看日志里的 `SDL renderer: opengl` / `software` 一行；"画面不对"时先看这一行。
