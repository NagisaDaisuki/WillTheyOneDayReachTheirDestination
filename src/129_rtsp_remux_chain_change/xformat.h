#pragma once
#include "xtools.h"
#include <atomic>
#include <map>
#include <memory>
#include <mutex>

extern "C" {
#include <libavcodec/avcodec.h>
}

struct XRational { // 1:1 复刻
  int num;         // Numerator
  int den;         // Denominator
};

//////////////////////////////////////////////////////////////
/// 封装和解封装的基类
//////////////////////////////////////////////////////////////
class XFormat {
public:
  //////////////////////////////////////////////
  /// 虚析构函数
  //////////////////////////////////////////////
  virtual ~XFormat();

  //////////////////////////////////////////////
  /// 参数复制函数
  //////////////////////////////////////////////
  bool CopyPara(int stream_index, AVCodecParameters *dst);
  bool CopyPara(int stream_index, AVCodecContext *dst);

  //////////////////////////////////////////////
  /// 返回智能指针，复制视频参数
  //////////////////////////////////////////////
  std::shared_ptr<XPara> CopyVideoPara();

  //////////////////////////////////////////////
  /// 返回智能指针，复制音频参数
  //////////////////////////////////////////////
  std::shared_ptr<XPara> CopyAudioPara();

  //////////////////////////////////////////////
  /// 设置上下文并清理上次设置的值
  /// 传递 NULL 相当于关闭上下文
  /// 线程安全
  //////////////////////////////////////////////
  void set_c(AVFormatContext *c);

  //////////////////////////////////////////////
  /// 设置 输入流索引 -> 输出流索引 映射
  /// 封装时输入的 stream_index 和输出的 stream_index 不保证一致，
  /// 必须显式映射，否则会把数据写进错误的流
  //////////////////////////////////////////////
  void SetStreamMap(int in_index, int out_index);

  //////////////////////////////////////////////
  /// 把输入流索引换算成本上下文的流索引，非法返回 -1
  /// 注意：内部不加锁，调用者需保证线程安全
  //////////////////////////////////////////////
  int OutStreamIndex(int in_index) const;

  //////////////////////////////////////////////
  /// 关闭并释放上下文（等价于 set_c(nullptr)，语义更清楚）
  //////////////////////////////////////////////
  void Close() { set_c(nullptr); }

  //////////////////////////////////////////////
  /// 设定超时时间
  //////////////////////////////////////////////
  void set_time_out_ms(int ms);

  //////////////////////////////////////////////
  /// 重置超时计时起点（打开连接 / 重连成功后调用）
  //////////////////////////////////////////////
  void ResetTimeout() { last_time_ms_ = NowMs(); }

  //////////////////////////////////////////////
  /// 判断是否超时：供 FFmpeg 的 interrupt_callback调用
  /// 回调可能在持有 mux_ 的线程里同步触发，所以这里不能再去
  /// 抢mux_
  /// 用原子变量保证线程安全
  //////////////////////////////////////////////
  bool IsTimeOut();

  //////////////////////////////////////////////
  /// 根据 timebase换算时间
  /// pkt->stream_index 为输入流索引，内部会转换成输出流索引并回写
  //////////////////////////////////////////////
  bool RescaleTime(AVPacket *pkt, long long offset_pts, XRational time_base);
  bool RescaleTime(AVPacket *pkt, long long offset_pts, AVRational *time_base);

  int audio_index() { return audio_index_; }
  int video_index() { return video_index_; }
  XRational video_time_base() { return video_time_base_; }
  XRational audio_time_base() { return audio_time_base_; }
  int video_codec_id() { return video_codec_id_; }

  /// <summary>
  /// 绑定"外部要求退出"的标志（通常是 XThread::is_exit_）
  /// 【新增】原来 Stop() 只能置标志后干等 join，
  /// 而线程可能正阻塞在 av_read_frame 里，只有超时到了才醒 ——
  /// 一次 Stop 要等一个完整的读超时。
  /// 绑定之后，退出请求可以直接从中断回调里打断阻塞的 I/O。
  /// 必须在开始读取之前调用（不要在读取过程中反复改绑）。
  /// </summary>
  void BindAbortFlag(std::atomic<bool> *flag) { abort_flag_ = flag; }

  // 判断是否连接成功
  // 【修复】读 atomic，原来是裸 bool
  bool is_connected() const {
    return is_connected_.load(std::memory_order_acquire);
  }

protected:
  // 给指定上下文挂中断回调；必须在 avformat_open_input 之前调用
  void ApplyInterrupt(AVFormatContext *c);

  // 超时时间 毫秒（原子，避免与回调产生数据竞争）
  std::atomic<int> time_out_ms_{0};
  // 上次接收到数据的时间
  std::atomic<long long> last_time_ms_{0};
  // 是否连接成功 用于判断断开重连
  std::atomic<bool> is_connected_{false};
  // 外部退出标志（可为空）
  std::atomic<bool> *abort_flag_{nullptr};

  // 封装解封装上下文
  AVFormatContext *c_{nullptr};
  // 针对c_上下文资源 互斥访问
  std::mutex mux_{};
  // video audio 在 stream 中的索引
  int video_index_{0};
  int audio_index_{1};
  // 视频编码器ID
  int video_codec_id_{0};
  // 视频音频时间基
  XRational video_time_base_{1, 25};
  XRational audio_time_base_{1, 9000};
  // 输入流索引 -> 输出流索引 (未设置的索引按 1:1 处理)
  std::map<int, int> stream_map_{};
};
