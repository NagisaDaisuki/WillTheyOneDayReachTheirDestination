#pragma once
#include "xformat.h"

//////////////////////////////////////////////////////////////
/// 媒体封装类
//////////////////////////////////////////////////////////////
class XMux : public XFormat {
public:
  ~XMux() override; // 析构函数

  //////////////////////////////////////////////////////////////
  /// 打开封装
  //////////////////////////////////////////////////////////////
  static AVFormatContext *Open(const char *url,
                               AVCodecParameters *video_para = nullptr,
                               AVCodecParameters *audio_para = nullptr);

  //////////////////////////////////////////////////////////////
  /// 写入头部信息
  //////////////////////////////////////////////////////////////
  bool WriteHeader();

  //////////////////////////////////////////////////////////////
  /// 写入pkt
  //////////////////////////////////////////////////////////////
  bool Write(AVPacket *pkt);

  //////////////////////////////////////////////////////////////
  /// 写入尾部信息
  //////////////////////////////////////////////////////////////
  bool WriteEnd();

  // 音视频时间基数
  void set_src_video_time_base(AVRational *tb);
  void set_src_audio_time_base(AVRational *tb);

  //////////////////////////////////////////////////////////////
  /// 登记"解封装侧"的流索引
  ///
  /// 【修复】Write() 原来用 pkt->stream_index == video_index() 判断哪一路，
  /// 但 video_index() 是**输出**上下文的索引（视频恒为 0）。
  /// 只要源把音频放在 0 号流，音频包就会被当成视频包用视频时间基换算、
  /// 写进错误的流。责任链传进来的 pkt->stream_index 是输入索引，
  /// 必须显式登记 + 建立映射（见 XMuxTask::Open 里的 SetStreamMap）。
  //////////////////////////////////////////////////////////////
  void set_src_video_index(int index) { src_video_index_ = index; }
  void set_src_audio_index(int index) { src_audio_index_ = index; }

  //////////////////////////////////////////////////////////////
  /// 已写入的最大 pts（毫秒，相对本文件起点）
  ///
  /// 【新增】mp4 的时长由 pts 决定，跟墙钟没有必然关系，
  /// 所以"录 5 秒"必须按这个值判断，不能用 MSleep(5000)。
  //////////////////////////////////////////////////////////////
  long long written_ms() const {
    return written_ms_.load(std::memory_order_relaxed);
  }

  //////////////////////////////////////////////////////////////
  /// 复用同一个 XMux 录第二个文件前复位文件级状态
  /// 【修复】原来 header_written_ 置 true 后永不复位，
  /// begin_*_pts_ 只有 WriteHeader() 才重置，跨文件复用会串味。
  //////////////////////////////////////////////////////////////
  void ResetForNewFile();

private:
  /// 记录已写入的最大 pts（必须在持 mux_ 时调用）
  void UpdateDurationLocked(AVPacket *pkt);

  AVRational *src_video_time_base_ = nullptr; // 视频时间基数
  AVRational *src_audio_time_base_ = nullptr; // 音频时间基数

  int src_video_index_ = -1; // 解封装侧视频流索引
  int src_audio_index_ = -1; // 解封装侧音频流索引

  // 全流共用的时间基准：第一个到达的包的 pts（记录在 anchor_tb_ 时间基下）
  // 【修复】原来音视频各自用自己的首帧归零，首帧 pts 的差值
  // 会变成一段固定的音画偏移；统一基准才保持原始音画关系。
  long long anchor_pts_ = 0;
  AVRational anchor_tb_{0, 0};
  bool anchor_valid_ = false;

  std::atomic<long long> written_ms_{0}; // 已写入媒体时长（毫秒）

  // header 未成功写入时 muxer 内部未初始化，不能写帧/trailer
  bool header_written_{false};
};
