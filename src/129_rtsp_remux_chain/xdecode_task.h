#pragma once
#include <memory> // std::shared_ptr<XPara> pending_para_
#include <mutex>  // mux_

#include "xdecode.h" // 成员 XDecode
#include "xtools.h"  // 直接基类 XThread、XAVPacketList

class XDecodeTask : public XThread {
public:
  ~XDecodeTask() override;

  /// <summary>
  /// 打开解码器
  /// </summary>
  /// <param name="para">音视频参数</param>
  /// <param name="stream_index">要解码的视频流索引（由解封装端提供，不要硬编码
  /// 0）</param> <returns></returns>
  bool Open(AVCodecParameters *para, int stream_index = 0);

  // 责任链处理函数（在解封装线程里被调用）
  void Do(AVPacket *pkt) override;

  //////////////////////////////////////////////////
  /// 线程安全，返回当前需要渲染的AVFrame，如果没有返回 nullptr
  /// need_view_ 控制渲染
  /// 返回结果需要用 XFreeFrame() 释放
  //////////////////////////////////////////////////
  AVFrame *GetFrame();

  // 责任链"重置"事件（断流/重连后由上游广播下来）
  void OnReset() override;

  // 责任链"参数变更"事件
  void OnParamChanged(XPara *para) override;

  // 线程主函数
  void Main() override;

  /// 队列丢包统计，方便排查"抓不到关键帧"
  size_t dropped_packets() { return pkt_list_.dropped(); }

private:
  /// 用参数创建/重建解码器（调用者需持 mux_）
  bool BuildCodec(AVCodecParameters *para);

  /// 在解码线程内处理"待重建/待 flush"请求（避免和 Send/Recv 抢解码器上下文）
  void ApplyPending();

  /// 把解码器内部已解出的帧全部取走，返回取到的帧数
  int DrainFrames();

  std::mutex mux_{};
  XDecode decode_{};
  XAVPacketList pkt_list_;  // AVPacket 队列
  AVFrame *frame_{nullptr}; // 解码后存储 frame

  int stream_index_{0}; // 【新增】目标视频流索引

  // 【新增】跨线程的"请求标志"：上游只负责置位，真正的动作在本线程里做。
  // 这样重建解码器/flush 不会和 Send/Recv 抢同一个 AVCodecContext。
  bool need_flush_{false};
  bool need_reopen_{false};
  // 是否需要渲染，每帧只渲染一次，通过 GetFrame获取
  bool need_view_{false};
  std::shared_ptr<XPara> pending_para_{};
};
