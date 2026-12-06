#include "xmux_task.h"
#include "xtools.h"

bool XMuxTask::Open(const char *url, AVCodecParameters *video_para,
                    AVRational *video_time_base, AVCodecParameters *audio_para,
                    AVRational *audio_time_base, int video_src_index,
                    int audio_src_index) {
  // 【修复】队列清空 + 文件级状态复位。
  // 原来 Stop() 之后队列里可能还留着上一段录制的包，
  // 第二次录制的 Main() 会先把这些旧包写进新文件，
  // 而且它们会先一步被当成时间基准，导致第二个文件的起点/时长错位。
  pkts_.Clear();
  xmux_.ResetForNewFile();

  auto c = xmux_.Open(url, video_para, audio_para);
  if (!c)
    return false;
  xmux_.set_c(c);
  xmux_.set_src_video_time_base(video_time_base);
  xmux_.set_src_audio_time_base(audio_time_base);

  // 【修复】显式建立"输入流索引 -> 输出流索引"的映射。
  // 输出流是按"先视频后音频"创建的，输入流的顺序并不保证一样，
  // 不映射就只能靠索引巧合，一旦源把音频放在 0 号流就会写串流。
  // 注意必须在 set_c() 之后设置：set_c() 内部会清空 stream_map_。
  int out_index = 0;
  if (video_para) {
    xmux_.set_src_video_index(video_src_index);
    xmux_.SetStreamMap(video_src_index, out_index++);
  }
  if (audio_para) {
    xmux_.set_src_audio_index(audio_src_index);
    xmux_.SetStreamMap(audio_src_index, out_index++);
  }
  return true;
}

void XMuxTask::Do(AVPacket *pkt) {
  // 【修复】Stop() 之后到达的包直接丢弃。
  // 原实现里 Main() 的循环条件是 while (!is_exit_)，退出标志一置位就跳出，
  // 队列里没写完的包（音频约 43 包/秒，最多攒 100 包 ≈ 1.5 秒媒体）
  // 全部被丢掉，然后才写 trailer —— 这正是"录 5 秒只出 4 秒"的直接原因。
  // 现在退出后不再入队，队列一定能在有限时间内排空。
  if (is_exit_.load(std::memory_order_acquire))
    return;

  pkts_.Push(pkt);

  // 本节点是责任链末尾，Next() 在链尾是空操作（不会再误报日志）
  Next(pkt);
}

void XMuxTask::Main() {
  xmux_.WriteHeader(); // 写入头部信息

  while (true) {
    auto pkt = pkts_.Pop(); // 取到一帧数据
    if (pkt) {
      xmux_.Write(pkt);
      // 打印标志
      std::cout << "W" << std::flush;
      // 写入成功后释放 pkt内存，避免内存泄露
      av_packet_free(&pkt);
      continue;
    }

    // 队列空：只有外部要求退出时才结束，否则继续等
    // 【修复】退出条件从"只看 is_exit_"改成"is_exit_ 且队列已排空"，
    // 保证 Stop() 之前收到的数据都会真正写进文件
    if (is_exit_.load(std::memory_order_acquire))
      break;
  }

  // 兜底再排空一次：Do() 里"读退出标志 -> 入队"不是原子操作，
  // 极窄的竞争窗口里可能刚好漏进最后一包
  AVPacket *rest = nullptr;
  while ((rest = pkts_.Pop(0)) != nullptr) {
    xmux_.Write(rest);
    av_packet_free(&rest);
  }

  xmux_.WriteEnd();     // 写 trailer（内部会先 flush interleave 缓冲）
  xmux_.set_c(nullptr); // 断开连接（关闭 IO + 释放上下文）
}
