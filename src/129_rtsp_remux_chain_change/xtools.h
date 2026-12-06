#pragma once
#include "xffmpeg_fwd.h" // 引入 FFmpeg 库结构体声明

// ---------------------------------------------------------------------------
// 标准库（全工程共用，业务头文件不要再重复 include）
// ---------------------------------------------------------------------------

// 只 include 本文件自己真正用到的标准库
#include <atomic>             // std::atomic<bool> is_exit_
#include <condition_variable> // XAVPacketList 的等待/唤醒
// #include <cstddef>            // size_t
#include <iostream> // XLogPrint 里的 std::cout
#include <list>     // XAVPacketList::pkts_
#include <mutex>    // std::mutex
#include <string>   // XLogPrint 的参数
#include <thread>   // std::thread th_

// 本工程自己的类，需要在前面声明（XThread 的接口里用到 XPara）
class XPara;
class XThread;
class XAVPacketList;

// ============================================================================
// 日志
// ============================================================================

// 日志级别 DEBUG INFO ERROR FATAL
enum XLogLevel {
  XLOG_TYPE_DEBUG,
  XLOG_TYPE_INFO,
  XLOG_TYPE_ERROR,
  XLOG_TYPE_FATAL,
};
#define LOG_MIN_LEVEL XLOG_TYPE_DEBUG

// 日志打印函数
inline void XLogPrint(int level, const char *file, int line,
                      const std::string &s) {
  static std::mutex log_mux; // C++11 起静态局部变量的初始化本身是线程安全的
  std::unique_lock<std::mutex> lock(log_mux);
  std::cout << level << ":" << file << ":" << line << ":\n" << s << std::endl;
}

#define XLOG(s, level)                                                         \
  if (level >= LOG_MIN_LEVEL)                                                  \
  XLogPrint(level, __FILE__, __LINE__, (s))

#define LOGDEBUG(s) XLOG(s, XLOG_TYPE_DEBUG)
#define LOGINFO(s) XLOG(s, XLOG_TYPE_INFO)
#define LOGERROR(s) XLOG(s, XLOG_TYPE_ERROR)
#define LOGFATAL(s) XLOG(s, XLOG_TYPE_FATAL)

// ============================================================================
// 工具函数（实现都在 xtools.cpp）
// ============================================================================

/// 打印 FFmpeg 错误码对应的可读文本
/// 【修复】原来它声明在 xcodec.h、定义在 xcodec.cpp，
/// 但 xformat.cpp / xdemux.cpp / xtools.cpp 都在用 —— 属于"隐藏依赖"：
/// 谁先 include 到 xcodec.h 谁才能编译，换个顺序就报"未声明"。
/// 现在统一放在工具层，任何文件都能用。
void PrintErr(int err);

/// 检查 FFmpeg 返回值，非 0 就打印错误并 return 0（只能在返回 bool/int
/// 的函数里用）
#define BERR(err)                                                              \
  if (err != 0) {                                                              \
    PrintErr(err);                                                             \
    return 0;                                                                  \
  }

/// 毫秒级睡眠
void MSleep(unsigned int ms);

/// 获取当前时间（毫秒，单调递增，用于超时判断）
long long NowMs();

/// 释放 Frame 函数 由用户调用
void XFreeFrame(AVFrame **frame);

// ============================================================================
// 三、线程基类（责任链节点）
//
// 设计要点：
//   · is_exit_ 用 std::atomic<bool>：跨线程可见，不需要 volatile、不需要加锁
//   · 生命周期用 life_mux_，责任链指针用 std::atomic<XThread*>：两件事分开
//   · Next() 只取一次下游快照，出锁之后再调 Do()：下游再慢也不占着上游的锁
//   · 新增 OnReset() / OnParamChanged() 两条"事件"通道，
//     解决"责任链只能传 AVPacket、传不了断流/参数变更"的问题
// ============================================================================

class XThread {
public:
  // 虚析构：即使调用者忘记 Stop()，析构时也会等待线程退出
  // 没有虚析构：通过XThread* 删除派生类对象是未定义行为
  // 派生类析构不会执行（资源泄露）
  // 派生类必须在自己的析构函数里先调用Stop()
  // 因为基类析构执行时派生类成员已经销毁，
  // 此时线程还在跑就会访问已释放内存
  virtual ~XThread();

  /// <summary>
  /// 启动线程接口（重复调用会被忽略，不会 terminate）
  /// </summary>
  virtual void Start();

  /// <summary>
  /// 停止线程接口（设置退出标志，等待线程退出）
  /// 直接终止线程会导致数据丢失，比如视频录制尾部moov
  /// 写入失败导致视频文件失效
  /// </summary>
  virtual void Stop();

  /// <summary>
  /// 执行任务函数，需要重载（线程安全）
  /// </summary>
  virtual void Do(AVPacket *pkt);

  /// <summary>
  /// 传递参数到下一个责任链函数（线程安全）
  /// </summary>
  virtual void Next(AVPacket *pkt);

  /// ------------------------------------------------------------
  /// 责任链"事件"通道
  /// 原设计里责任链只能传 AVPacket，所以"流断了""重连后参数变了"
  /// 这类控制信息根本传不出去，解码端也就无法 flush / 重建解码器
  /// 这是重连后花屏，报错的根本原因。
  ///
  /// OnReset(重置) 和 OnParamChanged(参数变更),
  /// 基类默认实现就是把事件继续往链下发
  /// ------------------------------------------------------------
  virtual void OnReset();
  virtual void OnParamChanged(XPara *para);

  /// <summary>
  /// 沿责任链向下广播"重置"事件（断流/重连/seek 之后掉用）
  /// </summary>
  void NextReset();

  /// <summary>
  /// 沿责任链向下广播"参数变更"事件
  /// </summary>
  void NextParam(XPara *para);

  /// <summary>
  /// 设置责任链下一个节点（线程安全）
  /// </summary>
  void set_next(XThread *xt) {
    // 用原子指针发布，读路径完全无锁
    next_.store(xt, std::memory_order_release);
  }

protected:
  /// <summary>
  /// 线程入口函数
  /// 纯虚函数 要求继承者必须重载
  /// </summary>
  virtual void Main() = 0;

  // 标志线程退出：多线程读写，必须用原子变量
  // 主线程 Stop()写，工作线程 Main()读
  std::atomic<bool> is_exit_{false};

  // 线程索引号（只在 Start/Stop 里持 life_mux_ 时读写）
  int index_{0};

private:
  std::thread th_{};
  //   life_mux_ 只保护 th_ 和 Start/Stop 的互斥
  //   next_    改用原子指针，不再需要锁
  std::mutex life_mux_{};

  // 责任链下一个节点，使用原子指针
  // 避免持续调用下游
  std::atomic<XThread *> next_{nullptr};
};

// ============================================================================
// 音视频参数
// ============================================================================

class XPara {
public:
  AVCodecParameters *para = nullptr; // 音视频参数
  AVRational *time_base = nullptr;   // 时间基数
  // 创建对象
  static XPara *Create();
  ~XPara();

private:
  // 私有禁止创建栈中对象
  XPara();
};

// ============================================================================
// 线程安全 AVPacketList
//
// 在 DecodeTask 中使用：责任链处理函数 XDecodeTask::Do（解封装线程）
// 先把 AVPacket 放入队列，解码线程再从队列里取出来解码 ——
// 用队列把"生产"和"消费"解耦，避免两个线程同时碰解码器。
// ============================================================================
class XAVPacketList {
public:
  // 析构时清空队列，否则线程退出时残留的包会泄露
  ~XAVPacketList();
  /// <summary>
  /// 取出一包。队列空时最多等待 timeout_ms 毫秒后返回 nullptr。
  /// 【修复】改用条件变量等待，替代原来"消费者自己 sleep(1ms) 轮询"的做法，
  /// 既省 CPU，也让 Stop() 的响应延迟可控。
  /// 返回的 AVPacket 由 List 自己分配，调用者负责 av_packet_free。
  /// </summary>
  AVPacket *Pop(int timeout_ms = 20);

  /// <summary>
  /// 放入一包（内部 av_packet_ref，调用者的 pkt 可以立刻 unref）
  /// 返回 false 表示分配/引用失败。
  /// </summary>
  bool Push(AVPacket *pkt);

  /// 清空队列（断流重连、线程退出时调用），线程安全
  void Clear();

  /// 队列内pkt数量和丢包数
  size_t size();
  size_t dropped();

  /// <summary>
  /// 设置队列上限（包数）。启动前调用，运行中调用不安全。
  /// </summary>
  void set_max_packets(size_t n) {
    if (n > 0)
      max_packets_ = n;
  }

private:
  /// 丢弃一个完整 GOP，避免把没有参考帧的残
  /// 包喂给解码器(调用者需要有 mux_)
  void DropOneGop();

  std::list<AVPacket *> pkts_; // 队列：尾插头出
  // 队列上限（包数）。
  // 【修复】原来是 100 包：AAC 一路约 43 包/秒（1024 采样）、视频约 25 包/秒，
  // 合计约 68 包/秒 —— 100 包只够 1.5 秒。写文件端稍微一落后，
  // Push 就立刻触发 DropOneGop() 真丢数据，录出来的时长和连续性都会飘。
  size_t max_packets_ = 800; // 约 11 秒的缓冲，足够吸收抖动
  size_t dropped_ = 0;       // 累计丢包数，便于观察抓不到关键帧的情况
  std::mutex mux_;             // 互斥锁
  std::condition_variable cv_; // 有数据/被清空时唤醒等待者
};

class XTools {};
