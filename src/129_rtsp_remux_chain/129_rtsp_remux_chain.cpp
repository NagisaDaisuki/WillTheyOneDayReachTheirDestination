#include "xdemux_task.h"
#include "xmux_task.h"
#include "xtools.h"
#include <cstdlib>

#define LIVE "rtsp://127.0.0.1:8554/live"
#define LIVE_HEVC "rtsp://127.0.0.1:8554/live_hevc"
#define LIVE_AV1 "rtsp://127.0.0.1:8554/live_av1"

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;

  const char *urls[] = {LIVE, LIVE_HEVC, LIVE_AV1};
  XDemuxTask demux_task;

  bool opened = false;
  for (auto url : urls) {
    if (demux_task.Open(url)) {
      opened = true;
      break;
    }
  }
  if (!opened) {
    LOGFATAL("main: 所有RTSP地址都打不开");
    return -1;
  }

  AVCodecParameters *video_para = nullptr;
  AVCodecParameters *audio_para = nullptr;
  AVRational *video_time_base = nullptr;
  AVRational *audio_time_base = nullptr;
  auto vpara = demux_task.CopyVideoPara();
  auto apara = demux_task.CopyAudioPara();

  if (vpara) {
    video_para = vpara->para;
    video_time_base = vpara->time_base;
  }
  if (apara) {
    audio_para = apara->para;
    audio_time_base = apara->time_base;
  }

  if (!video_para && !audio_para) {
    LOGFATAL("main: 没有拿到任何音视频参数");
    return -1;
  }

  std::cout << "video_index=" << demux_task.video_index()
            << " audio_index=" << demux_task.audio_index() << std::endl;

  // 重封装初始化
  XMuxTask mux_task;
  if (!mux_task.Open("rtsp_output1.mp4", video_para, video_time_base,
                     audio_para, audio_time_base, demux_task.video_index(),
                     demux_task.audio_index())) {
    LOGERROR("mux_task.Open failed!");
    return -1;
  }

  // 解码器打开后，设定解封装的下一个责任链对象
  demux_task.set_next(&mux_task);

  demux_task.Start();
  mux_task.Start();
  MSleep(5000);    // 录制5秒视频
  mux_task.Stop(); // 会先把队列里的包写完再写 trailer

  if (!mux_task.Open("rtsp_output2.mp4", video_para, video_time_base,
                     audio_para, audio_time_base, demux_task.video_index(),
                     demux_task.audio_index())) {
    LOGERROR("mux_task.Open failed");
    return -1;
  }

  mux_task.Start();
  MSleep(5000); // 录制五秒视频
  mux_task.Stop();

  // decode_task.Start();

  // 捕获系统 Ctrl+C 信号后置 g_exit 为 true
  // std::signal(SIGINT, OnSignal); // 注册信号机制
  // while (!g_exit && !view->IsExit()) {
  //   auto f =
  //       decode_task.GetFrame(); // 在函数内分配的 frame空间需要调用者手动释放
  //   if (!f) {
  //     // 没有新帧就短暂让出 CPU：原来这里是空 continue，
  //     // 主线程会以每秒近千次的频率空转抢 GetFrame 的锁，白烧一个核
  //     // （实测 50%+ CPU），还会跟解码线程抢同一个 mutex。
  //     MSleep(1); // 等待帧获取 IsExit()的判断 1ms 节流
  //     continue;
  //   }
  //   view->DrawFrame(f);
  //   XFreeFrame(&f);
  // }
  // 停止顺序：先停生产者（解封装），再停消费者（重封装）。
  demux_task.Stop();
  // 解链：责任链用的是裸指针，不解链的话下游对象一旦先销毁就是悬垂指针
  demux_task.set_next(nullptr);
  // decode_task.Stop();
  // view->Close(); // 最后再关闭渲染窗口
  // delete view;

  return EXIT_SUCCESS;
}
