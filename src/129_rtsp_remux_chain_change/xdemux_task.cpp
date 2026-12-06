#include "xdemux_task.h"
#include "xdemux.h"
#include "xtools.h"
#include <atomic>
#include <sstream>
extern "C" {
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
}

XDemuxTask::~XDemuxTask() { Stop(); }

int XDemuxTask::ConnectTimeoutMs() const {
  // 连接握手 + avformat_find_stream_info 比"读一个包"慢得多，
  // 原来写死 1 秒，经常刚连上就判超时，然后陷入无限重连。
  int ms = timeout_ms_ * 3;
  if (ms < 3000)
    ms = 3000;
  return ms;
}

bool XDemuxTask::WaitExit(int ms) {
  // 分片睡眠：Stop()只置 atomic 标志，这里必须能及时看到
  for (int waited = 0; waited < ms; waited += 50) {
    if (is_exit_)
      return false;
    MSleep(50);
  }
  return !is_exit_;
}

bool XDemuxTask::Open(std::string url, int timeout_ms) {
  if (timeout_ms <= 0)
    timeout_ms = 1000;

  this->url_ = url;
  this->timeout_ms_ = timeout_ms;

  // 断开之前的连接（内部会释放上下文并把 is_connected_ 置 false）
  demux_.Close();

  // 连接阶段用更宽松的超时，并且整段过程都受中断回调保护
  auto c = demux_.Open(url.c_str(), ConnectTimeoutMs());
  // 打开失败
  if (!c)
    return false;

  // 打开成功后再切回"读超时"：一个包等不到就认为断线
  demux_.set_time_out_ms(timeout_ms_);
  // 接管上下文（set_c 内部会重设 is_connected_/计时/中断回调）
  demux_.set_c(c);

  LOGDEBUG("XDemuxTask::Open end.");
  return true;
}

bool XDemuxTask::Reconnect(int &retry) {
  // 是退出流程触发的读失败，直接返回，不要重连也不要刷日志
  if (is_exit_)
    return false;

  // 已经断了，先把上下文明确释放掉（重复调用是空操作）
  demux_.Close();
  ++retry;

  // 指数退避：0.5s → 1s → 1.5s … 上限 5s
  // 【修复】原来没有任何退避，服务器一挂就以"连接超时"为周期疯狂重试
  int backoff = 500 * retry;
  if (backoff > 5000)
    backoff = 5000;

  {
    std::stringstream ss;
    ss << "XDemuxTask：读取失败(err=" << demux_.last_error() << ")，"
       << "ms后第 " << retry << " 次重连：" << url_;
    LOGERROR(ss.str());
  }

  if (!WaitExit(backoff))
    return false;

  // 【修复】检查重连返回值。原来是 Open(url_, timeout_ms_); 结果直接丢掉
  if (!Open(url_, timeout_ms_))
    return false;

  // ── 重连成功 ──
  // 【修复】把"参数可能变了"和"流已重置"这两件事沿责任链通知下去。
  // 这是原来完全没有的环节：解码端不知道流换了一段，仍然用旧参数、
  // 旧 pts 基准、旧缓冲在解，于是花屏/报错/延迟越来越大。
  auto para = CopyVideoPara();
  if (para)
    NextParam(para.get()); // 参数变更 → 下游按需重建解码器
  NextReset();             // 重置 → 下游清队列 + avcodec_flush_buffers

  retry = 0;
  LOGINFO("XDemuxTask: 重连成功");
  return true;
}

void XDemuxTask::Main() {
  // 【修复】把退出标志交给解封装层：
  // 这样 Stop() 不需要干等一个完整的读超时，中断回调会立刻打断阻塞中的 I/O
  demux_.BindAbortFlag(&is_exit_);

  AVPacket *pkt = av_packet_alloc();
  if (!pkt) {
    LOGFATAL("XDemuxTask: av_packet_alloc failed");
    return;
  }

  int retry = 0;
  int eagain_count = 0; // 连续“暂时没数据”的计数，用于软看门狗

  while (!is_exit_.load(std::memory_order_relaxed)) {
    int re = demux_.Read(pkt);
    if (re == XREAD_OK) {
      std::cout << "." << std::flush;
      // 成功解封装得到 pkt 时调用责任链下一个节点 Do 函数处理
      // 注意契约：pkt 的所有权仍在本函数，下游只能"借用"，
      // 需要在队列里留下来就必须自己 av_packet_ref（XAVPacketList::Push
      // 已经这么做了）
      Next(pkt);
      av_packet_unref(pkt); // 引用计数减一
      retry = 0;
      eagain_count = 0;

      // 【修复】不再 sleep(1ms)：av_read_frame 本身就是阻塞的，
      // 有数据就返回、没数据就等，额外的睡眠只会拖慢处理和 Stop()
      continue;
    }

    if (re == XREAD_AGAIN) {
      // 只是暂时没数据，连接是好的，等一下再读
      if (++eagain_count < timeout_ms_) {
        MSleep(1);
        continue;
      }
      // 【补充】有些服务器/网络设备不返回错误，而是一直返回 EAGAIN。
      // 这种情况下中断回调根本不会被调用，超时机制也就抓不到"卡死"。
      // 这里用一个软看门狗：连续 EAGAIN 超过一个读超时周期，同样按断线处理。
      LOGERROR("XDemuxTask: 长时间没有数据（持续 EAGAIN），按断线处理");
      eagain_count = 0;
      re = XREAD_ERROR;
    }

    // ── 读失败：一律按断线处理 ──
    // 【修复】不再判断 is_connected()，也不再只有"超时"才重连。
    // 任何读错误（EOF / RST / 超时 / 协议错误）都走重连流程。

    if (!Reconnect(retry)) {
      if (is_exit_)
        break;  // 是退出导致的，直接结束
      continue; // 重连失败，回到循环继续重试（退避会越来越长）
    }
  }

  av_packet_free(&pkt);
}
