#pragma once

// 只做前向声明，不做头文件包含和动态库引用(MSVC)
// 纯声明，零依赖，可以被任何头 include

// 容器 / 协议
struct AVFormatContext; // 封装/解封装上下文
struct AVInputFormat;   // 输入格式
struct AVOutputFormat;  // 输出格式
struct AVIOContext;     // I/O 上下文
struct AVDictionary;    // 打开选项（av_dict_*）

// 流与编解码
struct AVStream;          // 流（遍历 streams 时需要完整定义，仅在 .cpp 里）
struct AVCodecParameters; // 音视频参数
struct AVCodecContext;    // 编解码上下文
struct AVCodec;           // 编解码器

// 数据
struct AVPacket;   // 压缩数据包（责任链上传输的就是它）
struct AVFrame;    // 解码后的原始帧
struct AVRational; // 时间基 {num, den}

// 图像处理
struct SwsContext; // 缩放/像素格式转换上下文（xsws.h 用）
