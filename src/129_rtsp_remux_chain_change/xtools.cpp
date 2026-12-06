#include "xtools.h"
#include <atomic>
#include <chrono>
#include <mutex>
#include <sstream>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
}

// 打印 FFmpeg 错误码
// 原来定义在 xcodec.cpp，但 xtools.cpp / xformat.cpp / xdemux.cpp 都在调用它。
// 那是"隐藏依赖"：能不能链接上取决于链接顺序和文件是否被编进工程。
// 现在挪到工具层（它本来就是工具函数），声明在 xtools.h，任何文件都能直接用。
void PrintErr(int err) {
  char buf[1024] = {0};
  av_strerror(err, buf, sizeof(buf) - 1);
  std::cerr << buf << std::endl;
}

// 自定义睡眠函数（毫秒）
void MSleep(unsigned int ms) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// 单调递增的墙钟时间，单位毫秒
long long NowMs() {
  // steady_lock 单调递增，不受系统时间调整影响
  // 替换原来的 clock() 避免平台差异（MSVC 是墙钟，其他平台可能是 CPU时间）
  // auto now = std::chrono::steady_clock::now().time_since_epoch();
  // return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
      .count();
}

/// 释放 Frame 函数 由用户调用
void XFreeFrame(AVFrame **frame) {
  if (!frame || !*frame)
    return;
  av_frame_free(frame);
  *frame = nullptr;
}

XThread::~XThread() {
  // 兜底：正常流程里派生类析构函数已经 Stop 过，这里基本是空操作。
  // 但万一有人忘了 Stop，std::thread 析构时若仍 joinable 会直接
  // std::terminate， 所以这里再停一次。真正的正确做法是在派生类析构里显式
  // Stop()。
  Stop();
}

// 启动线程
void XThread::Start() {
  std::unique_lock<std::mutex> lock(life_mux_);
  // 防止重复启动
  if (th_.joinable()) {
    LOGERROR("XThread::Start(): 线程已经运行，忽略重复调用");
    return;
  }

  static std::atomic<int> i{0};
  index_ = ++i;
  is_exit_.store(false);
  th_ = std::thread(&XThread::Main, this);
  std::stringstream ss;
  ss << "XThread::Start(): " << index_ << "\n";
  LOGINFO(ss.str());
}

// 停止线程（设置退出标志，等待线程退出）
void XThread::Stop() {

  int idx{0};
  std::thread t{};
  {
    std::unique_lock<std::mutex> lock(life_mux_);
    idx = index_;
    is_exit_.store(true);

    if (th_.joinable()) {
      if (th_.get_id() == std::this_thread::get_id()) {
        // 在工作线程内部调用 Stop(): join自己会抛 异常/死锁
        // 只能 detach
        th_.detach();
        LOGERROR("XThread::Stop(): 在工作线程内部调用，已detach");
        return;
      }
      t = std::move(th_);
    }
  }

  if (t.joinable()) {
    std::stringstream ss;
    ss << "XThread::Stop() begin: " << idx << "\n";
    LOGINFO(ss.str());

    t.join(); // 等待子线程退出

    ss.str("");
    ss << "XThread::Stop() end: " << idx << "\n";
    LOGINFO(ss.str());
  }
}

void XThread::Do(AVPacket *pkt) {
  (void)pkt;
  // 【修复】这条日志原来写在 Next() 里，判断的却是"有没有下游节点"，
  // 于是任何责任链尾节点（例如 XMuxTask::Do 里最后再调一次 Next(pkt)）
  // 都会每个包误报一次"基类未重载 Do"——但实际上该节点的 Do 是重载过的。
  // "Do 没重载"只有一种情况：派生类没重载 Do，数据顺着链走到基类实现。
  // 所以告警必须放在基类 Do() 里，不能放在 Next() 里。
  LOGERROR("XThread::Do(): 基类未重载，数据被丢弃（责任链节点应重载 Do）");
}

void XThread::Next(AVPacket *pkt) {
  // 原实现是 std::unique_lock<std::mutex> lock(m_); next_->Do(pkt);
  // 也就是"持着锁跑完下游整条链"：
  //   · 下游一慢（入队、渲染、写文件），上游的锁就一直被占着，
  //     主线程调 set_next() 会被卡住；
  //   · std::mutex 不可重入，链条一旦形成回环（Do 里再回调自己/上游）
  //     立刻自死锁。
  XThread *n = next_.load(std::memory_order_acquire);
  if (!n)
    return; // 责任链末尾是正常状态，不是错误，不能打 ERROR
  n->Do(pkt);
}

void XThread::OnReset() {
  // 默认行为：自己不关心，继续把事件往链下传
  NextReset();
}

void XThread::OnParamChanged(XPara *para) { NextParam(para); }

void XThread::NextReset() {
  XThread *n = next_.load(std::memory_order_acquire);
  if (n)
    n->OnReset();
}

void XThread::NextParam(XPara *para) {
  XThread *n = next_.load(std::memory_order_acquire);
  if (n)
    n->OnParamChanged(para);
}

XPara *XPara::Create() { return new XPara(); }

XPara::XPara() {
  para = avcodec_parameters_alloc();
  time_base = new AVRational();
}

XPara::~XPara() {
  if (para) {
    avcodec_parameters_free(&para);
  }
  if (time_base) {
    delete time_base;
    time_base = nullptr;
  }
}

// ---------------------------------------------------------------------------
// XAVPacketList
// ---------------------------------------------------------------------------
XAVPacketList::~XAVPacketList() { Clear(); }

AVPacket *XAVPacketList::Pop(int timeout_ms) {

  std::unique_lock<std::mutex> lock(mux_);
  // 原实现是 Pop() 空了就返回 nullptr，由调用者 sleep(1ms) 再试，
  // 空转烧 CPU，而且 Stop() 的响应精度也被这个 sleep 卡住。
  // wait_for 在没有数据时让出 CPU，有数据时 Push 会 notify 唤醒。
  if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                    [this] { return !pkts_.empty(); })) {
    return nullptr; // 超时队列仍然为空
  }

  if (pkts_.empty())
    return nullptr;
  auto pkt = pkts_.front();
  pkts_.pop_front();
  return pkt;
}

bool XAVPacketList::Push(AVPacket *pkt) {
  if (!pkt)
    return false;

  // 生成新的 AVPacket 对象，引用计数+1
  // 引用计数共享底层数据，不拷贝像素，线程安全；
  // 这样上游在 Next() 返回后立刻 av_packet_unref(pkt) 也不会影响队列里的副本
  AVPacket *p = av_packet_alloc();
  if (!p)
    return false;
  if (av_packet_ref(p, pkt) < 0) {
    av_packet_free(&p); // 释放分配的 pkt
    return false;
  }

  {
    std::unique_lock<std::mutex> lock(mux_);
    if (pkts_.size() >= max_packets_) {
      DropOneGop();
    }
    pkts_.push_back(p);
  }

  cv_.notify_one(); // 唤醒正在 Pop 里等待的消费线程
  return true;
}

void XAVPacketList::Clear() {
  {
    std::unique_lock<std::mutex> lock(mux_);
    for (auto p : pkts_) {
      av_packet_free(&p);
    }
    pkts_.clear();
  }
  cv_.notify_all();
}

size_t XAVPacketList::size() {
  std::unique_lock<std::mutex> lock(mux_);
  return pkts_.size();
}

size_t XAVPacketList::dropped() {
  std::unique_lock<std::mutex> lock(mux_);
  return dropped_;
}

void XAVPacketList::DropOneGop() {

  // 原实现的丢弃逻辑是：
  //  if (队头是关键帧) { 丢掉这一个关键帧; return; }
  //  while (队头不是关键帧) { 丢掉; }
  // 第一个分支只丢掉"关键帧自己"，后面的 P/B 帧全部留着，
  // 而它们已经失去了参考帧 —— 解码器拿到只会报错刷屏，
  // 这和注释里写的"将关键帧后一段 GOP 全部清理"完全不符。
  //
  // 正确做法：从队头一直丢到"下一个关键帧之前"，丢完队列头部依然是
  // 一个可以独立解码的关键帧。
  size_t n = 0;
  bool found = false;
  for (auto it = pkts_.begin(); it != pkts_.end(); ++it, ++n) {
    if (n > 0 && ((*it)->flags & AV_PKT_FLAG_KEY)) {
      found = true;
      break;
    }
  }

  // 队列里迟迟等不到下一个关键帧（码流 GOP 特别长 / 关键帧丢失），
  // 只丢最旧的一包，避免把队列一次性清空导致画面彻底停住
  if (!found)
    n = 1;

  while (n-- > 0 && !pkts_.empty()) {
    av_packet_free(&pkts_.front());
    pkts_.pop_front();
    ++dropped_;
  }
}
