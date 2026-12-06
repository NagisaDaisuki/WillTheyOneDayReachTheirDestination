#include "xdecode.h"
#include <iostream>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
}

//////////////////////////////////////////////////
/// 发送解码
//////////////////////////////////////////////////
int XDecode::Send(const AVPacket *pkt) {
  std::unique_lock<std::mutex> lock(mtx_);
  if (!c_)
    return XCODEC_ERROR;

  int re = avcodec_send_packet(c_, pkt);
  // 成功发送包到pkt
  if (re == 0)
    return XCODEC_OK;

  // 读到不完整包或读到结尾
  if (re == AVERROR(EAGAIN))
    return XCODEC_AGAIN;
  if (re == AVERROR_EOF)
    return XCODEC_ERROR;

  // avcodec_send_packet()错误
  PrintErr(re);
  return XCODEC_ERROR;
}

//////////////////////////////////////////////////
/// 获取解码
//////////////////////////////////////////////////
bool XDecode::Recv(AVFrame *frame) {
  std::unique_lock<std::mutex> lock(mtx_);
  if (!c_)
    return false;

  // 软解：直接解码到用户传进来的 frame 中
  if (!c_->hw_device_ctx) {
    auto re = avcodec_receive_frame(
        c_, frame); // 这里在渲染的时候不能直接动传入的frame
    if (re == 0)
      return true;
    return false;
  }

  // 硬解：分配一个临时的 frame 接收显存数据
  AVFrame *tmp_hw_frame = av_frame_alloc();
  auto re = avcodec_receive_frame(c_, tmp_hw_frame);
  if (re == 0) {
    // 显存转内存，转移到用户的 frame 里
    re = av_hwframe_transfer_data(frame, tmp_hw_frame, 0);
    av_frame_free(&tmp_hw_frame); // 临时硬件帧用完必须立即释放
    if (re != 0) {
      PrintErr(re);
      return false;
    }
    return true;
  }

  // 硬解失败(如EAGAIN的清理)
  av_frame_free(&tmp_hw_frame);
  return false;
}

//////////////////////////////////////////////////
/// 获取缓存
//////////////////////////////////////////////////
std::vector<AVFrame *> XDecode::End() {
  std::vector<AVFrame *> res{};
  // 取出缓存当中的数据
  std::unique_lock<std::mutex> lock(mtx_);
  if (!c_)
    return res;

  auto re = avcodec_send_packet(c_, NULL); // 洗出缓冲区中的 pkt
  if (re < 0 && re != AVERROR_EOF)
    return res;

  while (true) {
    AVFrame *out_frame = nullptr;

    if (!c_->hw_device_ctx) { // 软解
      out_frame = av_frame_alloc();
      re = avcodec_receive_frame(c_, out_frame);
      if (re < 0) {
        av_frame_free(&out_frame);
        break;
      }
    } else { // 硬解
      AVFrame *hw_frame = av_frame_alloc();
      re = avcodec_receive_frame(c_, hw_frame);
      if (re < 0) {
        av_frame_free(&hw_frame); // 失败，释放硬件帧
        break;
      }
      out_frame = av_frame_alloc();
      re = av_hwframe_transfer_data(out_frame, hw_frame, 0);
      av_frame_free(&hw_frame); // 硬件帧用完立即销毁，不管成功失败
      if (re != 0) {
        PrintErr(re);
        av_frame_free(&out_frame); // 转换失败，释放软件帧
        break;
      }
    }
    res.push_back(out_frame);
    std::cout << out_frame->format << "-" << std::flush;
  }

  return res;
}

//////////////////////////////////////////////////
/// 清空解码器内部缓冲
//////////////////////////////////////////////////
void XDecode::Flush() {
  std::unique_lock<std::mutex> lock(mtx_);
  if (!c_)
    return;
  avcodec_flush_buffers(c_);
}

//////////////////////////////////////////////////
/// 初始化硬件加速 初始值3-> AV_HWDEVICE_TYPE_VAAPI
//////////////////////////////////////////////////
bool XDecode::initHW(int type) {
  std::unique_lock<std::mutex> lock(mtx_);
  if (!c_)
    return false;

  AVBufferRef *hw_device_ctx = nullptr; // 硬件加速上下文
  auto re = av_hwdevice_ctx_create(&hw_device_ctx, (AVHWDeviceType)type, NULL,
                                   NULL, 0);
  if (re != 0) {
    PrintErr(re);
    return false;
  }
  c_->hw_device_ctx = hw_device_ctx;
  std::cout << "Hardware Acceleration: " << type << std::endl;
  return true;
}
