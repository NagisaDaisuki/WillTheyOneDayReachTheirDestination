#include "xdecode_task.h"
#include "xtools.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

XDecodeTask::~XDecodeTask() {
  Stop();
  // 清理 pkt 队列
  pkt_list_.Clear();
}

bool XDecodeTask::BuildCodec(AVCodecParameters *para) {
  if (!para) {
    LOGERROR("XDecodeTask::BuildCodec: para is null!");
    return false;
  }

  auto c = XDecode::Create(para->codec_id, false);
  if (!c) {
    LOGERROR("XDecode::Create failed!");
    return false;
  }

  if (avcodec_parameters_to_context(c, para) < 0) {
    LOGERROR("avcodec_parameters_to_context failed!");
    avcodec_free_context(&c);
    return false;
  }

  decode_.set_c(c);
  if (!decode_.Open()) {
    LOGERROR("decode_.Open() failed!");
    return false;
  }

  LOGINFO("Open codec success!");
  return true;
}

bool XDecodeTask::Open(AVCodecParameters *para, int stream_index) {
  if (!para) {
    LOGERROR("para is null!");
    return false;
  }

  std::unique_lock<std::mutex> lock(mux_);
  stream_index_ = stream_index;
  return BuildCodec(para);
}

void XDecodeTask::Do(AVPacket *pkt) {
  std::cout << "#" << std::flush; // 成功调用责任链
  if (!pkt)
    return;
  if (pkt->stream_index != stream_index_)
    return;
  pkt_list_.Push(pkt);
}

void XDecodeTask::OnReset() {
  pkt_list_.Clear();

  std::unique_lock<std::mutex> lock(mux_);
  need_flush_ = true;

  LOGINFO("XDecodeTask::OnReset: 流可能已经被重置，需要重新flush");
}

void XDecodeTask::OnParamChanged(XPara *para) {
  if (!para || !para->para)
    return;

  pkt_list_.Clear();

  std::unique_lock<std::mutex> lock(mux_);

  if (!pending_para_)
    pending_para_.reset(XPara::Create());
  avcodec_parameters_copy(pending_para_->para, para->para);
  if (para->time_base && pending_para_->time_base)
    *pending_para_->time_base = *para->time_base;

  need_reopen_ = true;

  LOGINFO(
      "XDecodeTask::OnParamChanged: 流参数可能已经发生改变，需要重新打开流");
}

void XDecodeTask::ApplyPending() {

  std::unique_lock<std::mutex> lock(mux_);

  if (need_reopen_) {
    need_reopen_ = false;
    need_flush_ = false;

    if (pending_para_) {
      LOGINFO("XDecodeTask: 以新接收到的流参数重新构造解码器");
      if (!BuildCodec(pending_para_->para))
        LOGERROR("XDecodeTask: 解码器重新构造完成");
      pending_para_.reset();
    }
    return;
  }

  if (need_flush_) {
    need_flush_ = false;
    decode_.Flush(); // 只要重新 flush残留在缓存中的 pkt
  }
}

int XDecodeTask::DrainFrames() {
  int n = 0;
  while (!is_exit_) {
    std::unique_lock<std::mutex> lock(mux_);
    if (!frame_)
      break;
    if (!decode_.Recv(frame_))
      break;

    ++n;
    std::cout << "@" << std::flush;
    need_view_ = true; // 成功接收到一帧，可以渲染
  }
  return n;
}

void XDecodeTask::Main() {
  {
    std::unique_lock<std::mutex> lock(mux_);
    if (!frame_) {
      frame_ = av_frame_alloc();
    }
    if (!frame_) {
      LOGFATAL("XDecodeTask: av_frame_alloc failed");
      return;
    }
  }

  while (!is_exit_) {
    ApplyPending(); // 先判断是否需要重新打开解码器或刷新缓存内 frame

    AVPacket *pkt = pkt_list_.Pop(20);
    // 暂时有一帧或几帧丢失不影响整体视频，
    // 继续下一轮循环
    if (!pkt)
      continue;

    for (int i = 0; i < 16 && !is_exit_; ++i) {
      int re = decode_.Send(pkt);
      if (re == XCODEC_AGAIN) {
        if (DrainFrames() == 0)
          break;
        continue;
      }
      break;
    }
    av_packet_free(&pkt);
    DrainFrames();
  }

  {
    std::unique_lock<std::mutex> lock(mux_);
    if (frame_)
      XFreeFrame(&frame_); // 线程结束时释放资源
  }
}

AVFrame *XDecodeTask::GetFrame() {
  std::unique_lock<std::mutex> lock(mux_);
  if (!need_view_ || !frame_ || !frame_->buf[0])
    return nullptr;
  auto f = av_frame_alloc();
  auto re = av_frame_ref(f, frame_);
  if (re != 0) {
    av_frame_free(&f);
    PrintErr(re);
    return nullptr;
  }
  need_view_ = false; // 只渲染一次
  return f;
}
