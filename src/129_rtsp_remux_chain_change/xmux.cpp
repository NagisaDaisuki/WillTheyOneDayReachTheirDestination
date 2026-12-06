#include "xmux.h"
#include <iostream>
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/mathematics.h>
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

void XMux::ResetForNewFile() {
  std::unique_lock<std::mutex> lock(mux_);
  header_written_ = false;
  anchor_pts_ = 0;
  anchor_tb_ = {0, 0};
  anchor_valid_ = false;
  written_ms_.store(0, std::memory_order_relaxed);
  src_video_index_ = -1;
  src_audio_index_ = -1;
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
  //
  // 注意：流必须先视频后音频的顺序创建 ——
  // XMuxTask::Open 里的 SetStreamMap 就是按这个顺序推算输出索引的。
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

  // 新文件 = 新时间轴：基准和已写入时长必须清零
  anchor_pts_ = 0;
  anchor_tb_ = {0, 0};
  anchor_valid_ = false;
  written_ms_.store(0, std::memory_order_relaxed);

  // 打印输出上下文
  av_dump_format(c_, 0, c_->url, 1);
  // is_output 为1
  return true;
}

bool XMux::Write(AVPacket *pkt) {
  std::unique_lock<std::mutex> lock(mux_);
  if (!c_ || !header_written_ || !pkt)
    return false;

  // 没读到 pts 的包无法参与时间轴，按 0 处理（保持原逻辑）
  if (pkt->pts == AV_NOPTS_VALUE) {
    pkt->pts = 0;
    pkt->dts = 0;
  }

  // 【修复】用"输入流索引"判断这是哪一路。
  // 原来的判断是 pkt->stream_index == video_index()，而 video_index()
  // 是输出上下文的索引（视频恒为 0），输入流顺序一旦不同就会把音频包
  // 用视频时间基换算并写进错误的流。
  AVRational *tb = nullptr;
  if (pkt->stream_index == src_video_index_)
    tb = src_video_time_base_;
  else if (pkt->stream_index == src_audio_index_)
    tb = src_audio_time_base_;
  else {
    LOGDEBUG("XMux::Write(): 未登记的流索引，丢弃该包");
    return false;
  }
  if (!tb || tb->num == 0 || tb->den == 0)
    return false;

  // 【修复】所有流共用一个时间基准：第一个到达的包（pts/dts 取小，
  // 避免 B 帧让 dts 变负触发 muxer 的 dts 非单调报错）。
  // 原来音视频各自用自己首帧归零，两路首帧 pts 的差值就成了固定音画偏移。
  if (!anchor_valid_) {
    anchor_pts_ = pkt->pts;
    if (pkt->dts != AV_NOPTS_VALUE && pkt->dts < anchor_pts_)
      anchor_pts_ = pkt->dts;
    anchor_tb_ = *tb;
    anchor_valid_ = true;
  }
  // 基准换算到"当前这一路"的时间基
  const long long offset_pts = av_rescale_q(anchor_pts_, anchor_tb_, *tb);

  lock.unlock(); // 进入 RescaleTime 会再次加锁，避免死锁
  const bool ok = RescaleTime(pkt, offset_pts, tb);
  lock.lock();
  if (!ok)
    return false;

  // 记录已写入的最大 pts（毫秒）：上游"按媒体时间录制"靠它判断该收尾了
  UpdateDurationLocked(pkt);

  // 写入一帧数据，内部缓冲排序 pts, 通过 pkt = null 可以写入缓冲
  auto re = av_interleaved_write_frame(c_, pkt);
  BERR(re);

  return true;
}

bool XMux::WriteEnd() {
  std::unique_lock<std::mutex> lock(mux_);
  if (!c_ || !header_written_)
    return false;

  // 先把内部 interleave 缓冲刷出去，再写 trailer
  av_interleaved_write_frame(c_, NULL);

  // 写入尾部 trailer
  auto re = av_write_trailer(c_);
  BERR(re);

  LOGINFO("XMux::WriteEnd(): 已写入媒体时长 " +
          std::to_string(written_ms_.load(std::memory_order_relaxed)) + " ms");
  header_written_ = false;
  return true;
}

void XMux::UpdateDurationLocked(AVPacket *pkt) {
  if (!c_ || pkt->pts == AV_NOPTS_VALUE)
    return;
  // RescaleTime 已经把 stream_index 回写成输出索引
  if (pkt->stream_index < 0 || pkt->stream_index >= (int)c_->nb_streams)
    return;
  const AVRational out_tb = c_->streams[pkt->stream_index]->time_base;
  if (out_tb.num == 0 || out_tb.den == 0)
    return;
  const long long ms = av_rescale_q(pkt->pts, out_tb, AVRational{1, 1000});
  if (ms > written_ms_.load(std::memory_order_relaxed))
    written_ms_.store(ms, std::memory_order_relaxed);
}
