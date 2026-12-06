#include "xdecode.h"
#include "xtools.h"
#include <iostream>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
}

XDecode::~XDecode() { av_frame_free(&recv_frame_); }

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
/// 契约：返回 false 时 frame 的内容保持原样（不清空）
/// 注意 avcodec_receive_frame() 入口会先 av_frame_unref(frame)，
/// 所以绝不能把调用者的 frame 直接传进去：
/// 解码器暂时没帧可出（EAGAIN）时，调用者上一帧的数据会被清成空壳，
/// 表现为"解码线程一直有帧输出，但渲染端一帧也拿不到，画面定格"。
/// 这里先解到内部复用的 recv_frame_，成功后再 move 到调用者的 frame。
//////////////////////////////////////////////////
bool XDecode::Recv(AVFrame *frame) {
  if (!frame)
    return false;

  std::unique_lock<std::mutex> lock(mtx_);
  if (!c_)
    return false;

  if (!recv_frame_) {
    recv_frame_ = av_frame_alloc();
    if (!recv_frame_)
      return false;
  }

  // 显存/内存数据都先收到内部帧里，取不到就原样返回
  auto re = avcodec_receive_frame(c_, recv_frame_);
  if (re != 0)
    return false;

  if (!c_->hw_device_ctx) { // 软解：直接搬引用，无拷贝
    av_frame_unref(frame);
    av_frame_move_ref(frame, recv_frame_);
    return true;
  }

  // 硬解：显存转内存后再交给调用者
  // 同样先转到临时帧，避免转换失败时把调用者的 frame 弄丢
  AVFrame *sw_frame = av_frame_alloc();
  if (!sw_frame)
    return false;
  re = av_hwframe_transfer_data(sw_frame, recv_frame_, 0);
  if (re != 0) {
    PrintErr(re);
    av_frame_free(&sw_frame);
    return false;
  }
  av_frame_unref(frame);
  av_frame_move_ref(frame, sw_frame);
  av_frame_free(&sw_frame);
  return true;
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
