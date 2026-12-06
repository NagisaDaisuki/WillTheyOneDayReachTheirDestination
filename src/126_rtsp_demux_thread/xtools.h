#pragma once
#include <atomic>
#include <iostream>
#include <mutex>
#include <thread>

// 日志级别 DEBUG INFO ERROR FATAL
enum XLogLevel {
  XLOG_TYPE_DEBUG,
  XLOG_TYPE_INFO,
  XLOG_TYPE_ERROR,
  XLOG_TYPE_FATAL,
};
#define LOG_MIN_LEVEL XLOG_TYPE_DEBUG
#define XLOG(s, level)                                                         \
  if (level >= LOG_MIN_LEVEL)                                                  \
    std::cout << level << ":" << __FILE__ << ":" << __LINE__ << ":\n"          \
              << s << std::endl;
#define LOGDEBUG(s) XLOG(s, XLOG_TYPE_DEBUG)
#define LOGINFO(s) XLOG(s, XLOG_TYPE_INFO)
#define LOGERROR(s) XLOG(s, XLOG_TYPE_ERROR)
#define LOGFATAL(s) XLOG(s, XLOG_TYPE_FATAL)

// 自定义睡眠函数（毫秒）
void MSleep(unsigned int ms);

// 单调递增的墙钟时间，单位毫秒
long long NowMs();

class XThread {
public:
  // 虚析构：即使调用者忘记 Stop()，析构时也会等待线程退出
  virtual ~XThread();

  /// <summary>
  /// 启动线程接口
  /// </summary>
  virtual void Start();

  /// <summary>
  /// 停止线程接口（设置退出标志，等待线程退出）
  /// 直接终止线程会导致数据丢失，比如视频录制尾部moov
  /// 写入失败导致视频文件失效
  /// </summary>
  virtual void Stop();

protected:
  /// <summary>
  /// 线程入口函数
  /// 纯虚函数 要求继承者必须重载
  /// </summary>
  virtual void Main() = 0;

  // 标志线程退出：多线程读写，必须用原子变量
  std::atomic_bool is_exit_{false};

  // 线程索引号
  int index_{};

private:
  std::thread th_{};
  std::mutex mux_{};
};

class XTools {};
