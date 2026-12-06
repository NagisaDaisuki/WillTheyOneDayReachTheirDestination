#include "xmux.h"
#include <iostream>
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

void XMux::set_src_video_time_base(AVRational *tb) {
  if (!tb)
    return;
  std::unique_lock<std::mutex> lock(mux_);
  if (!src_video_time_base_)
    src_video_time_base_ = new AVRational();
  src_video_time_base_->num = tb->num;
  src_video_time_base_->den = tb->den;
}

void XMux::set_src_audio_time_base(AVRational *tb) {
  if (!tb)
    return;
  std::unique_lock<std::mutex> lock(mux_);
  if (!src_audio_time_base_)
    src_audio_time_base_ = new AVRational();
  src_audio_time_base_->num = tb->num;
  src_audio_time_base_->den = tb->den;
}

XMux::~XMux() {
  std::unique_lock<std::mutex> lock(mux_);
  if (src_video_time_base_) {
    delete src_video_time_base_;
    src_video_time_base_ = nullptr;
  }
  if (src_audio_time_base_) {
    delete src_audio_time_base_;
    src_audio_time_base_ = nullptr;
  }
}

AVFormatContext *XMux::Open(const char *url, AVCodecParameters *video_para,
                            AVCodecParameters *audio_para) {
  AVFormatContext *c = nullptr;
  // 创建上下文
  // 直接通过 url推断格式
  auto re = avformat_alloc_output_context2(&c, NULL, NULL, url);
  BERR(re);

  // 添加 视频流和音频流
  // 改前问题：这里无条件 new 两条流。输入是纯视频时，音频流的
  // codecpar->codec_id 还是 AV_CODEC_ID_NONE，avformat_write_header
  // 会直接失败（"sample rate not set"），纯音频源同理。
  if (video_para) {
    auto vs = avformat_new_stream(c, NULL);
    if (!vs) {
      avformat_free_context(c);
      return nullptr;
    }
    avcodec_parameters_copy(vs->codecpar, video_para);
  }

  if (audio_para) {
    auto as = avformat_new_stream(c, NULL);
    if (!as) {
      avformat_free_context(c);
      return nullptr;
    }
    avcodec_parameters_copy(as->codecpar, audio_para);
  }

  if (c->nb_streams == 0) {
    std::cerr << "输出上下文没有可用流" << std::endl;
    avformat_free_context(c);
    return nullptr;
  }

  // 打开 IO
  // url 写入文件
  re = avio_open(&c->pb, url, AVIO_FLAG_WRITE);
  BERR(re);
  return c;
}

bool XMux::WriteHeader() {
  std::unique_lock<std::mutex> lock(mux_);
  if (!c_)
    return false;

  auto re = avformat_write_header(c_, NULL);
  BERR(re);

  header_written_ = true;

  // 打印输出上下文
  av_dump_format(c_, 0, c_->url, 1);
  // is_output 为1
  this->begin_video_pts_ = -1; // 原视频开始pts
  this->begin_audio_pts_ = -1; // 原音频开始pts
  return true;
}

bool XMux::Write(AVPacket *pkt) {
  std::unique_lock<std::mutex> lock(mux_);
  if (!c_ || !header_written_)
    return false;

  // 没读到 pts重构考虑通过duration计算
  if (pkt->pts == AV_NOPTS_VALUE) {
    pkt->pts = 0;
    pkt->dts = 0;
  }
  if (pkt->stream_index == video_index()) {
    if (begin_video_pts_ < 0)
      begin_video_pts_ = pkt->pts;
    lock.unlock(); // 进入 RescaleTime可能会再次加锁，避免死锁
    RescaleTime(pkt, begin_video_pts_, src_video_time_base_);
    lock.lock();
  }
  if (pkt->stream_index == audio_index()) {
    if (begin_audio_pts_ < 0)
      begin_audio_pts_ = pkt->pts;
    lock.unlock(); // 进入 RescaleTime可能会再次加锁，避免死锁
    RescaleTime(pkt, begin_audio_pts_, src_audio_time_base_);
    lock.lock();
  }
  // 打印当前写入 pts
  std::cout << pkt->pts << " " << std::flush;

  // 写入一帧数据，内部缓冲排序 pts, 通过 pkt = null 可以写入缓冲
  auto re = av_interleaved_write_frame(c_, pkt);
  BERR(re);

  return true;
}

bool XMux::WriteEnd() {
  std::unique_lock<std::mutex> lock(mux_);
  if (!c_ || !header_written_)
    return false;
  av_interleaved_write_frame(c_, NULL);

  // 写入尾部 trailer
  auto re = av_write_trailer(c_);
  BERR(re);
  return true;
}
