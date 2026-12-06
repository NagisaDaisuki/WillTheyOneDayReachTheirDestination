#pragma once
#include "xmux.h"
#include "xtools.h"

//////////////////////////////////////////////////////////////
/// 责任链重封装任务（链尾节点）
///
/// 生产/消费解耦：解封装线程在 Do() 里只入队，
/// 本类自己的 Main() 线程取包、换算时间、写文件。
/// Stop() 的语义是"关入口 -> 排空队列 -> 写 trailer"，
/// 保证录出来的文件尾部和文件时长都是完整的。
//////////////////////////////////////////////////////////////
class XMuxTask : public XThread {
public:
  void Main() override;

  /// <summary>
  /// 打开封装文件
  /// </summary>
  /// <param name="url">输出地址</param>
  /// <param name="video_para">视频参数</param>
  /// <param name="video_time_base">视频时间基数</param>
  /// <param name="audio_para">音频参数</param>
  /// <param name="audio_time_base">音频时间基数</param>
  /// <param name="video_src_index">视频在解封装中的流索引</param>
  /// <param name="audio_src_index">音频在解封装中的流索引</param>
  /// <returns></returns>
  bool Open(const char *url, AVCodecParameters *video_para = nullptr,
            AVRational *video_time_base = nullptr,
            AVCodecParameters *audio_para = nullptr,
            AVRational *audio_time_base = nullptr, int video_src_index = 0,
            int audio_src_index = 1);

  // 接收数据（由解封装线程调用）
  void Do(AVPacket *pkt) override;

  //////////////////////////////////////////////////////////////
  /// 已写入的媒体时长（毫秒）
  ///
  /// 【新增】录制长度不能用墙钟衡量：MSleep(5000) 到点就 Stop，
  /// 而文件时长是由 pts 决定的，两者中间还隔着一个队列，
  /// 结果就是"跑 5 秒、文件却不是 5 秒"。
  /// 正确做法是等这里真的写到目标时长再收尾。
  //////////////////////////////////////////////////////////////
  long long WrittenMs() const { return xmux_.written_ms(); }

  /// 是否已经写够 duration_ms 毫秒的媒体数据
  bool ReachedDuration(int duration_ms) const {
    return WrittenMs() >= (long long)duration_ms;
  }

  /// 队列里还没写出去的包数（调试/观察用）
  size_t queued() { return pkts_.size(); }

private:
  XMux xmux_;
  XAVPacketList pkts_; // AVPacket 队列
};
