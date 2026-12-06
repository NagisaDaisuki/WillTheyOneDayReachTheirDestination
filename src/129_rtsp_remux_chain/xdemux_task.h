#pragma once
#include "xdemux.h"
#include "xtools.h"
#include <memory>
#include <string>

//////////////////////////////////////////////////////////////
/// 责任链解封装任务类
//////////////////////////////////////////////////////////////
class XDemuxTask : public XThread {
public:
  //////////////////////////////////////////////////////////////
  /// 派生类析构先 Stop(), 保证 demux_ 成员
  /// 还活着时线程已退出
  //////////////////////////////////////////////////////////////
  ~XDemuxTask() override;

  //////////////////////////////////////////////////////////////
  /// 重载线程函数
  //////////////////////////////////////////////////////////////
  void Main() override;

  //////////////////////////////////////////////////////////////
  /// 打开解封装
  /// @para url rtsp地址
  /// @para timeout_ms 超时时间
  /// @return 是否打开成功
  //////////////////////////////////////////////////////////////
  bool Open(std::string url, int timeout_ms = 1000);

  //////////////////////////////////////////////////////////////
  /// 关闭连接
  /// （线程安全，内部会释放上下文并把 is_connected_ 置 false）
  //////////////////////////////////////////////////////////////
  void Close() { demux_.Close(); }

  //////////////////////////////////////////////////////////////
  /// 复制视频参数, 在 demux_ 成功打开
  /// 后调用直接复制视频参数
  //////////////////////////////////////////////////////////////
  std::shared_ptr<XPara> CopyVideoPara() { return demux_.CopyVideoPara(); }
  std::shared_ptr<XPara> CopyAudioPara() { return demux_.CopyAudioPara(); }

  /// 视频流索引（解码端用它过滤包，不要再硬编码 0）
  int video_index() { return demux_.video_index(); }
  /// 音频流索引
  int audio_index() { return demux_.audio_index(); }

  bool is_connected() const { return demux_.is_connected(); }

private:
  /// 连接 + find_stream_info 的超时（读超时的 3 倍，最少 3 秒）
  int ConnectTimeoutMs() const;
  /// 分片等待，期间可被 Stop() 打断；返回 false 表示外部要求退出
  bool WaitExit(int ms);
  /// 断线后的重连流程（退避 + 上报新参数 + 广播重置）
  bool Reconnect(int &retry);

  XDemux demux_{};
  std::string url_;
  int timeout_ms_ = 0; // 超时时间
};
