#include "xdemux_task.h"
#include "xmux_task.h"
#include "xtools.h"
#include <cstdlib>
#include <sstream>
// #include "xdecode_task.h"
// #include "xvideo_view.h"
// #include <csignal> // 添加对SDL渲染窗口的退出信号捕捉
// #include <atomic>

// static std::atomic<bool> g_exit{false};
// static void OnSignal(int) { g_exit.store(true, std::memory_order_relaxed); }

#define LIVE "rtsp://127.0.0.1:8554/live"
#define LIVE_HEVC "rtsp://127.0.0.1:8554/live_hevc"
#define LIVE_AV1 "rtsp://127.0.0.1:8554/live_av1"

//////////////////////////////////////////////////////////////
/// 录制一段固定"媒体时长"的文件
///
/// 【修复】原来是：
///   mux_task.Start();
///   MSleep(5000);
///   mux_task.Stop();
/// 两个问题叠在一起，所以录出来的文件时长永远不是 5 秒：
///   1) MSleep 走的是墙钟，而文件时长完全由 pts 决定，
///      中间还隔着一个 XAVPacketList 队列，两者没有必然关系；
///   2) Stop() 一置退出标志 Main() 就跳出，队列里没写完的包被丢掉，
///      尾部直接截断（文件会偏短，且每次抖动量都不一样）。
/// 现在改成等 mux 真的写够 duration_ms 的媒体时间再收尾，
/// 墙钟只作为"源断流/无数据"时的保护上限，避免死等。
//////////////////////////////////////////////////////////////
static bool RecordOnce(XMuxTask *mux_task, XDemuxTask *demux_task,
                       AVCodecParameters *video_para,
                       AVRational *video_time_base,
                       AVCodecParameters *audio_para,
                       AVRational *audio_time_base, const char *url,
                       int duration_ms) {
  if (!mux_task->Open(url, video_para, video_time_base, audio_para,
                      audio_time_base, demux_task->video_index(),
                      demux_task->audio_index())) {
    LOGERROR("RecordOnce: mux_task.Open failed");
    return false;
  }

  mux_task->Start();

  const long long wall_begin = NowMs();
  // 保护上限：按 2 倍时长 + 3 秒，源没数据时不至于永远卡住
  const long long wall_limit = (long long)duration_ms * 2 + 3000;

  while (!mux_task->ReachedDuration(duration_ms)) {
    if (NowMs() - wall_begin > wall_limit) {
      LOGERROR("RecordOnce: 达到墙钟保护上限，按已写入时长收尾");
      break;
    }
    MSleep(10);
  }

  {
    std::stringstream ss;
    ss << "RecordOnce: " << url << " 实际写入 " << mux_task->WrittenMs()
       << " ms，队列残留 " << mux_task->queued() << " 包";
    LOGINFO(ss.str());
  }

  // Stop() 语义：置退出标志 -> Do() 停止收新包 -> Main() 排空队列
  // -> 写 trailer -> 关闭上下文并 join
  mux_task->Stop();
  return true;
}

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;

  const char *urls[] = {LIVE, LIVE_HEVC, LIVE_AV1};
  XDemuxTask demux_task;

  bool opened = false;
  for (auto url : urls) {
    if (demux_task.Open(url)) {
      opened = true;
      break;
    }
  }
  if (!opened) {
    LOGFATAL("main: 所有RTSP地址都打不开");
    return -1;
  }

  AVCodecParameters *video_para = nullptr;
  AVCodecParameters *audio_para = nullptr;
  AVRational *video_time_base = nullptr;
  AVRational *audio_time_base = nullptr;
  auto vpara = demux_task.CopyVideoPara();
  auto apara = demux_task.CopyAudioPara();

  if (vpara) {
    video_para = vpara->para;
    video_time_base = vpara->time_base;
  }
  if (apara) {
    audio_para = apara->para;
    audio_time_base = apara->time_base;
  }
  if (!video_para && !audio_para) {
    LOGFATAL("main: 没有拿到任何音视频参数");
    return -1;
  }

  std::cout << "video_index=" << demux_task.video_index()
            << " audio_index=" << demux_task.audio_index() << std::endl;

  // 重封装初始化
  XMuxTask mux_task;

  // 初始化渲染
  // auto view = XVideoView::Create();
  // // view->Init(1280, 720); // 先用占位尺寸建窗口
  // view->Init(vpara->para);

  // XDecodeTask decode_task;
  // if (!decode_task.Open(vpara->para, demux_task.video_index()))
  //   return -1;

  // 设定解封装的下一个责任链对象
  demux_task.set_next(&mux_task);

  demux_task.Start();

  // 录制 5 秒（按媒体时间）
  RecordOnce(&mux_task, &demux_task, video_para, video_time_base, audio_para,
             audio_time_base, "rtsp_output1.mp4", 5000);
  // 再录一段 5 秒
  RecordOnce(&mux_task, &demux_task, video_para, video_time_base, audio_para,
             audio_time_base, "rtsp_output2.mp4", 5000);

  // decode_task.Start();

  // 捕获系统 Ctrl+C 信号后置 g_exit 为 true
  // std::signal(SIGINT, OnSignal); // 注册信号机制
  // while (!g_exit && !view->IsExit()) {
  //   auto f =
  //       decode_task.GetFrame(); // 在函数内分配的 frame空间需要调用者手动释放
  //   if (!f) {
  //     // 没有新帧就短暂让出 CPU：原来这里是空 continue，
  //     // 主线程会以每秒近千次的频率空转抢 GetFrame 的锁，白烧一个核
  //     // （实测 50%+ CPU），还会跟解码线程抢同一个 mutex。
  //     MSleep(1); // 等待帧获取 IsExit()的判断 1ms 节流
  //     continue;
  //   }
  //   view->DrawFrame(f);
  //   XFreeFrame(&f);
  // }
  // 停止顺序：先停生产者（解封装），再停消费者（重封装）。
  demux_task.Stop();
  // 解链：责任链用的是裸指针，不解链的话下游对象一旦先销毁就是悬垂指针
  demux_task.set_next(nullptr);
  // decode_task.Stop();
  // view->Close(); // 最后再关闭渲染窗口
  // delete view;

  return EXIT_SUCCESS;
}
