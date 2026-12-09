# 小智老人陪护系统

面向独居老人的居家陪护原型，由自制 ESP32-S3 陪护终端、飞书家属端、双摄像头和穿戴手表组成。老人可以通过语音设置提醒、给家属留言；家属可以远程查看画面、安排定时观察，并在手表检测到疑似跌倒时接收告警。

<p align="center">
  <img src="docs/elderly-guardian/system-prototype.jpg" alt="小智老人陪护系统实物" width="760">
</p>

## 主要功能

| 模块 | 已实现功能 |
| --- | --- |
| 老人终端 | 语音唤醒和对话、本地闹钟与倒计时、用药提醒、按键呼叫家属。收到的家属留言先显示文字，按确认键可播报。 |
| 飞书家属端 | 双向留言、管理提醒、从病例图片提取信息并录入档案、设置定时观察。 |
| 摄像头 | 网页切换两路画面，一号摄像头支持双轴云台控制，二号只提供画面。支持拍照和服务端图像分析。 |
| 穿戴手表 | 显示时间和心率，查看今日提醒、家属留言和天气。六轴姿态传感器触发疑似跌倒时，手表先显示 SOS 倒计时，未取消再通知家属。 |

## 硬件与实现

- **陪护主板：** 自制 ESP32-S3 PCB，连接 SPI LCD、ES8388 音频编解码器、麦克风、扬声器、XL9555 IO 扩展、按键、蜂鸣器和 TF 卡。提醒和照护档案可在主板本地保存。
- **摄像头与云台：** 两路摄像头覆盖不同位置；一号云台使用两个舵机调整水平和俯仰角度。
- **穿戴手表：** ESP32-S3、圆形 LCD、BMI270 六轴传感器和 MAX30102 心率传感器。疑似跌倒由手表根据运动数据初筛，和服务端的图像分析是两条独立的流程。

<p align="center">
  <img src="docs/elderly-guardian/custom-board.jpg" alt="自制陪护主板" width="360">
  <img src="docs/elderly-guardian/camera-gimbal.jpg" alt="双轴云台原型" width="360">
</p>

老人语音或飞书消息由服务端解析为结构化任务，再交给对应模块执行。例如，“十分钟后提醒我”由主板保存任务并在到点后响铃；“每隔一段时间观察一次”则由服务端按计划调度摄像头。硬件不直接执行对话文本。

## 源码与编译

**本仓库公开的是陪护主板固件，不包含配套服务端、摄像头或手表的独立源码。** 表中的跨设备功能需要对应设备和服务一起运行。

- [主板适配](main/boards/elderly-guardian)：屏幕、按键、音频、TF 卡、提醒、云台与家属留言。
- [语音和音频处理](main/audio)：唤醒、录音和播放。
- [通信协议](main/protocols)：主板与服务端的消息交互。

使用 ESP-IDF 5.5.2 或更新版本。执行 `idf.py menuconfig` 后，在 **Board Type** 选择 **Elderly Guardian**；烧录前将 `COMx` 换成实际串口。

```powershell
idf.py set-target esp32s3
idf.py menuconfig
idf.py build
idf.py -p COMx flash monitor
```

## 开源与使用说明

主板固件基于 [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) 的语音交互底座，配套服务基于 [xiaozhi-esp32-server](https://github.com/xinnan-tech/xiaozhi-esp32-server) 扩展。许可证见 [LICENSE](LICENSE)。

本项目是课程设计原型，不是医疗器械，也不能替代紧急呼叫和人工照护。
