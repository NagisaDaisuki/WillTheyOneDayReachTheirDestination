#include "xdemux_task.h"
#include "xtools.h"
#include <cstdlib>

#define LIVE "rtsp://127.0.0.1:8554/live"
#define LIVE_HEVC "rtsp://127.0.0.1:8554/live_hevc"
#define LIVE_AV1 "rtsp://127.0.0.1:8554/live_av1"

int main(int argc, char *argv[]) {
  XDemuxTask demux_task;
  if (!demux_task.Open(LIVE)) {
    LOGERROR("open rtsp failed!");
    return EXIT_FAILURE;
  }
  demux_task.Start();

  // 按回车后主动停止并等待线程退出，避免栈对象析构时线程仍 joinable
  getchar();
  demux_task.Stop();
  return EXIT_SUCCESS;
}
