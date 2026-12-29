#ifndef CAMERA_H
#define CAMERA_H

#pragma warning(disable : 4819) // 解决SDK中包含中文问题；忽略C4819错误
#include <iostream>
#include <string>
#include <QDebug>
#include <QImage>
#include <QObject>
#include <QSettings>
#include <queue>
#ifdef USE_OPENVINO
    #include "yolov8_openvino.h"
#else
    #include "yolov8_tensorrt.h"
#endif
#include <vector>
#include <modbus.h>
#include <QCoreApplication>
#include <HCNetSDK.h>
#include <plaympeg4.h>
#include <PlayM4.h>
#include <MvCameraControl.h>
#include "videosavethread.h"

enum CameraMode
{
    CAMERA_MODE_LOCAL_VIDEO = 0,
    CAMERA_MODE_HCNET = 1,
    CAMERA_MODE_MVCC = 2
};

struct CameraConfig
{
    QString name = "相机";
    int mode = CAMERA_MODE_HCNET; // 0本地视频 1海康监控 2海康工业
    QString videoPath; // 本地视频路径
    QString cameraIp; // 海康监控IP
    int cameraPort = 8000; // 海康监控端口
    QString cameraUsername; // 海康监控用户名
    QString cameraPassword; // 海康监控密码
    QString mvccSerialNumber; // 海康工业相机序列号
    QString mvccIp; // 海康工业相机IP
};

struct LuosiROIConfig
{
    bool enabled = false;
    QRect rect = QRect(0, 0, 0, 0);
    QColor color = QColor("#00ff00");
    float opacity = 0.5f;
    int lineWidth = 5;
    int targetNum = 0; // 达标数量
    bool lockReached = false; // 达标后锁定
};

// 相机线程类
class Camera : public QObject
{
    Q_OBJECT
public:
    Camera(QObject *parent = nullptr);
    ~Camera();
    static std::queue<cv::Mat> gImage;
    static bool m_mvccDeviceLost;
    static void CALLBACK MvccImageCallBack(unsigned char *pData, MV_FRAME_OUT_INFO_EX *pFrameInfo, void *pUser);
    static void CALLBACK MvccExceptionCallBack(unsigned int nMsgType, void *pUser);
    bool connectPLC(); // 连接PLC
    void disconnectPLC(); // 断开PLC连接
    bool initMvcc(); // 初始化MVCC相机
    void cleanupMvcc(); // 清理MVCC相机资源
    bool isMvccConnected(); // 检查MVCC相机是否连接
    bool reconnectMvcc(); // 重新连接MVCC相机
    void resetDetectionState(); // 复位检测状态
    void setProbabilityThreshold(float threshold);
    void setNumberConfig(int chilunNum, int luosiNum, bool chilunLock, bool luosiLock);
    // 图像缩放控制
    void setScaleImage(bool enable);
    void setScaleWidth(int w);
    void setScaleHeight(int h);
    void setScaleKeepAspect(bool keep);
    // 时间戳显示控制
    void setShowTimestamp(bool enable);
    void setTimestampFontSize(int size);
    void setTimestampColor(const QString &color);
    void setTimestampPos(int x, int y);
    // ROI 检测控制
    void enableROIDetection(bool enable); // 启用或禁用ROI检测
    void setRoiX(int x);
    void setRoiY(int y);
    void setRoiW(int w);
    void setRoiH(int h);
    void setRoiColor(QString color);
    void setRoiOpacity(float opacity);
    void setRoiLineWidth(int lineWidth);
    // 启用或禁用螺丝ROI过滤
    void enableLuosiROI(bool enable);
    // 是否使用螺丝ROI达标数量作为总达标数
    void setLuosiUseReachedCount(bool enable);
    // 螺丝ROI检测控制
    void setLuosiROIs(const QList<LuosiROIConfig> &rois);
    // 动作检测控制
    void processActionDetection(const std::vector<bool> &actions);
    void setActionConfig(bool pEnableAction, const QVector<int> &pEnabledActions, bool pIncludeActionInResult, const QVector<int> &pOrderedActions);
    bool isActionsCompleted();
    void setRecordVideo(bool enable);
    void setSaveErrorVideo(bool enable);
    void setForceSaveVideo(bool enable);
    void setSaveErrorLog(bool enable);
    void saveErrorLog(const QString &message); // 保存错误日志
    // 设定PLC参数
    void setD(int address, int value); // 设置整型D元件
    void set32D(int address, int32_t value); // 设置整型D元件
    QImage cvMat2QImage(const cv::Mat &mat);
    void stop_camera();
    void closeDevice(); // 关闭设备

signals:
    // 给主线程发消息
    void sendImgToAutoMain(cv::Mat img, double left_tuoshuizhou, double right_tuoshuizhou, double left_dashuifeng, double right_dashuifeng, double theta_t, double theta_d, bool result);
    void sendQImgToAutoMain(QImage img);
    void finished();
    void updateActionState(std::vector<bool> actionGroup);
    void sendQStringtoMain(QString message);
    void sendResult(QString left_tuoshuizhou, QString right_tuoshuizhou, QString left_dashuifeng, QString right_dashuifeng, QString theta_t, QString theta_d, QString result);
    void sendNumber(QString str_chilun_num, QString str_luosi_num);
    void finishedthread();
    void updateLabelState(bool p1, bool p2, bool p3);
    void refreshLogView();
    void updateStatistics(bool result);
    void send_connectstate(bool state);
    // 视频录制线程控制信号（跨线程，自动排队到保存线程执行）
    void sigStartRecording(const cv::Mat &originalFrame, const cv::Mat &resultFrame, const QString &timestamp);
    void sigWriteFrame(const cv::Mat &originalFrame, const cv::Mat &resultFrame);
    void sigStopRecording(bool save);

private:
    QString iniFilePath = "D:\\jiance\\work_process.ini"; // 工序检测配置文件
    bool Camera_thread_flag;
    YoloV8 *yoloV8 = nullptr;
    cv::Mat BGR_image;
    int id;
    bool cameraOpened = false;
    bool isGrabbingFlag = false;
    // PLC (ModbusTCP)
    modbus_t *ctx = nullptr;
    int rc;
    uint16_t query[MODBUS_TCP_MAX_ADU_LENGTH];
    uint32_t query32D[MODBUS_TCP_MAX_ADU_LENGTH];
    uint8_t queryM[MODBUS_TCP_MAX_ADU_LENGTH];
    // 本地视频
    cv::VideoCapture cap;
    // HCNetSDK (监控相机)
    NET_DVR_USER_LOGIN_INFO lpLoginInfo = {0};
    NET_DVR_DEVICEINFO_V40 lpDeviceInfo = {0}; // NET_DVR_DEVICEINFO_V40
    NET_DVR_PREVIEWINFO struPlayInfo; // NET_DVR_PREVIEWINFO_V30
    WORD wPort = 8000;
    LONG lUserID;
    // MV_CC (工业相机)
    CameraMode m_cameraMode;
    void *m_mvccHandle = NULL;
    bool m_scaleImage = false; // 是否缩放显示图像
    int m_scaleWidth = 640; // 缩放目标宽度
    int m_scaleHeight = 640; // 缩放目标高度
    bool m_scaleKeepAspect = false; // 缩放是否保持等比例
    bool m_showTimestamp = false; // 是否在图像上叠加时间戳
    int m_timestampFontSize = 32; // 时间戳字号
    QString m_timestampColor = "#ffffff"; // 时间戳颜色
    int m_timestampX = 10; // 时间戳X坐标
    int m_timestampY = 90; // 时间戳Y坐标
    // 系统状态
    enum ProcessState { WAIT_P1, WAIT_P2, WAIT_P3, COMPLETE, ALARM };
    ProcessState currentState = WAIT_P1;
    std::vector<std::string> classes = {"process1", "process2", "process3"};
    std::vector<bool> actionGroup = {false, false, false, false, false}; // "luosi_left_bottom", "luosi_left_top", "luosi_right_bottom", "luosi_right_top", "place_chilun"; //动作序列
    float probabilityThreshold = 0.25f; // 置信度阈值
    // 用于存储每个类别的计数
    int CHILUN_NUM = 1; // 标准齿轮数
    int LUOSI_NUM = 4; // 标准螺丝数
    bool chilunLockMode = false; // 齿轮数量锁定显示模式
    bool luosiLockMode = false; // 螺丝数量锁定显示模式
    bool chilunLatched = false; // 齿轮达标锁存（锁定模式用）
    bool luosiLatched = false; // 螺丝达标锁存（锁定模式用）
    // ROI参数
    bool roiDetectionEnabled = false; // ROI检测启用状态
    int roi_x = 0;
    int roi_y = 0;
    int roi_w = 0;
    int roi_h = 0;
    QString roi_color = "#00ff00"; // ROI颜色
    float roi_opacity = 0.5f; // ROI透明度
    int roi_line_width = 5; // ROI矩形线宽
    bool useLuosiROI = false; // 螺丝ROI过滤启用状态
    bool useLuosiReachedCount = false; // 是否按ROI达标个数统计螺丝检测数
    std::vector<LuosiROI> luosiROIs; // 螺丝专用ROI列表
    // 动作检测配置
    bool enableAction = false; // 动作检测启用状态
    QVector<int> enabledActions; // 启用的动作索引列表（用户勾选的所有动作）
    bool includeActionInResult = false; // 动作检测是否计入结果判定
    QVector<int> orderedActions; // 顺序检测的动作索引列表（按用户指定的顺序）
    bool saveErrorLogEnabled = false; // 是否保存错误日志
    bool res_flag = false; // 结果标志位
    bool chilun_flag = false; // 齿轮标志位
    int luosi_flag = 0; // 螺丝标志位
    int cur_keti = 0; // 当前keti计数
    int last_keti = 0; // 上次keti计数
    // 滑动窗口相关变量，用于平滑壳体检测结果
    std::deque<bool> keti_history; // 存储最近 KETI_WINDOW_SIZE 个壳体检测结果
    const int KETI_WINDOW_SIZE = 4; // 滑动窗口大小
    const int KETI_THRESHOLD = 2; // 判定壳体存在的阈值
    bool recording = false;
    QString currentVideoTimestamp; // 当前录制时间戳（用于日志）
    QString baseVideoPath = QCoreApplication::applicationDirPath() + "/saved_videos/";
    // 视频录制/保存线程（独立于相机线程，避免IO阻塞画面）
    VideoSaveThread *videoSaveThread = nullptr;

public slots:
    void run();
};

#endif // CAMERA_H
