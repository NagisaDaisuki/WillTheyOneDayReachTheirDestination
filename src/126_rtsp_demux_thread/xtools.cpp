#include "xtools.h"
#include <chrono>
#include <sstream>

// 自定义睡眠函数（毫秒）
void MSleep(unsigned int ms) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// 单调递增的墙钟时间，单位毫秒
long long NowMs() {
  // steady_lock 单调递增，不受系统时间调整影响
  // 替换原来的 clock() 避免平台差异（MSVC 是墙钟，其他平台可能是 CPU时间）
  auto now = std::chrono::steady_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

XThread::~XThread() {
  // 防止 std::thread 析构时仍 joinable 导致 std::terminate
  Stop();
}

// 启动线程
void XThread::Start() {
  std::unique_lock<std::mutex> lock(mux_);
  // 防止重复启动
  if (th_.joinable())
    return;
  static std::atomic<int> i{0};
  index_ = ++i;
  is_exit_.store(false);
  th_ = std::thread(&XThread::Main, this);
  std::stringstream ss;
  ss << "XThread::Start(): " << index_ << "\n";
  LOGINFO(ss.str());
}

// 停止线程（设置退出标志，等待线程退出）
void XThread::Stop() {
  std::unique_lock<std::mutex> lock(mux_);
  is_exit_.store(true);

  if (!th_.joinable())
    return;

  std::stringstream ss;
  ss << "XThread::Stop() begin: " << index_ << "\n";
  LOGINFO(ss.str());

  th_.join(); // 等待子线程退出

  ss.str("");
  ss << "XThread::Stop() end: " << index_ << "\n";
  LOGINFO(ss.str());
}
