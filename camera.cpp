#include "camera.h"
#include <QDebug>
#include <QMutex>
#include <QImage>
#include <QImageReader>
#include <QThread>
#include <string>
#include <QSettings>
#include <QDateTime>
#include <QFile>
#include <QPainter>

std::queue<cv::Mat> Camera::gImage;
bool Camera::m_mvccDeviceLost = false;
LONG g_nPort = -1; // 初始化为-1表示未获取端口
LONG nUser = 1;
QMutex queueMutex;

// 数据解码回调函数，
// 功能：将YV_12格式的视频数据流转码为可供opencv处理的BGR类型的图片数据，并实时显示。
void CALLBACK DecCBFun(long nPort, char *pBuf, long nSize, FRAME_INFO *pFrameInfo, long nUser, long nReserved2)
{
    if (pFrameInfo->nType == T_YV12)
    {
        // std::cout << "the frame infomation is T_YV12" << std::endl;
        cv::Mat YUVImage(pFrameInfo->nHeight + pFrameInfo->nHeight / 2, pFrameInfo->nWidth, CV_8UC1, (unsigned char *)pBuf);
        cv::Mat bgrImage;
        cv::cvtColor(YUVImage, bgrImage, cv::COLOR_YUV2BGR_YV12);
        // cv::imshow("RGBImage1", bgrImage);
        // cv::waitKey(15);
        QMutexLocker locker(&queueMutex);
        if (Camera::gImage.size() > 5)
        {
            Camera::gImage.pop();
        }
        Camera::gImage.push(bgrImage);
    }
}

// 实时视频码流数据获取 回调函数
void CALLBACK g_RealDataCallBack_V30(LONG lPlayHandle, DWORD dwDataType, BYTE *pBuffer, DWORD dwBufSize, void *pUser)
{
    if (dwDataType == NET_DVR_STREAMDATA) // 码流数据
    {
        if (dwBufSize > 0 && g_nPort != -1)
        {
            if (!PlayM4_InputData(g_nPort, pBuffer, dwBufSize))
            {
                std::cout << "fail input data" << std::endl;
            }
            else
            {
                // std::cout << "success input data" << std::endl;
            }
        }
    }
}

// 海康工业相机 MV_CC 图像回调函数
void CALLBACK Camera::MvccImageCallBack(unsigned char *pData, MV_FRAME_OUT_INFO_EX *pFrameInfo, void *pUser)
{
    if (pFrameInfo == NULL || pData == NULL)
        return;

    cv::Mat imageMat;
    int width = pFrameInfo->nWidth;
    int height = pFrameInfo->nHeight;

    switch (pFrameInfo->enPixelType)
    {
    case PixelType_Gvsp_Mono8:
    {
        imageMat = cv::Mat(height, width, CV_8UC1, pData);
        cv::cvtColor(imageMat, imageMat, cv::COLOR_GRAY2BGR);
        break;
    }
    case PixelType_Gvsp_RGB8_Packed:
    {
        imageMat = cv::Mat(height, width, CV_8UC3, pData);
        cv::cvtColor(imageMat, imageMat, cv::COLOR_RGB2BGR);
        break;
    }
    case PixelType_Gvsp_BGR8_Packed:
    {
        imageMat = cv::Mat(height, width, CV_8UC3, pData);
        break;
    }
    case PixelType_Gvsp_BayerRG8:
    {
        cv::Mat gray(height, width, CV_8UC1, pData);
        cv::cvtColor(gray, imageMat, cv::COLOR_BayerBG2BGR);
        break;
    }
    case PixelType_Gvsp_BayerRG10:
    {
        cv::Mat gray16(height, width, CV_16UC1, pData);
        cv::Mat gray8;
        gray16.convertTo(gray8, CV_8UC1, 1.0 / 4.0);
        cv::cvtColor(gray8, imageMat, cv::COLOR_BayerBG2BGR);
        break;
    }
    case PixelType_Gvsp_BayerRG12:
    {
        cv::Mat gray16(height, width, CV_16UC1, pData);
        cv::Mat gray8;
        gray16.convertTo(gray8, CV_8UC1, 1.0 / 16.0);
        cv::cvtColor(gray8, imageMat, cv::COLOR_BayerBG2BGR);
        break;
    }
    case PixelType_Gvsp_YUV422_YUYV_Packed:
    {
        cv::Mat yuv(height, width, CV_8UC2, pData);
        cv::cvtColor(yuv, imageMat, cv::COLOR_YUV2BGR_YUYV);
        break;
    }
    case PixelType_Gvsp_YUV422_Packed:
    {
        cv::Mat yuv(height, width, CV_8UC2, pData);
        cv::cvtColor(yuv, imageMat, cv::COLOR_YUV2BGR_UYVY);
        break;
    }
    default:
        qDebug() << "MVCC unsupported pixel format:" << pFrameInfo->enPixelType;
        return;
    }

    QMutexLocker locker(&queueMutex);
    if (Camera::gImage.size() > 5)
    {
        Camera::gImage.pop();
    }
    Camera::gImage.push(imageMat.clone());
}

void CALLBACK Camera::MvccExceptionCallBack(unsigned int nMsgType, void *pUser)
{
    if (nMsgType == MV_EXCEPTION_DEV_DISCONNECT)
    {
        Camera::m_mvccDeviceLost = true;
        qDebug() << "MVCC ExceptionCallBack: device disconnected!";
    }
    else
        qDebug() << QString("MVCC ExceptionCallBack: nMsgType [0x%1]").arg(nMsgType, 0, 16);
}

Camera::Camera(QObject *parent)
{
    videoSaveThread = new VideoSaveThread();
    // 将视频保存线程的信号桥接给外部（DirectConnection：在保存线程内直接转发，避免排队到相机线程被阻塞的 run 阻塞）
    connect(videoSaveThread, &VideoSaveThread::sendQStringtoMain, this, &Camera::sendQStringtoMain, Qt::DirectConnection);
    // 视频控制信号连接（跨线程，自动排队到保存线程）
    connect(this, &Camera::sigStartRecording, videoSaveThread, &VideoSaveThread::doStartRecording, Qt::QueuedConnection);
    connect(this, &Camera::sigWriteFrame, videoSaveThread, &VideoSaveThread::doWriteFrame, Qt::QueuedConnection);
    connect(this, &Camera::sigStopRecording, videoSaveThread, &VideoSaveThread::doStopRecording, Qt::QueuedConnection);
    // 视频拷贝完成后由保存线程触发日志刷新
    connect(videoSaveThread, &VideoSaveThread::errorVideoSaved, this, &Camera::refreshLogView, Qt::DirectConnection);
}

Camera::~Camera()
{
}

void Camera::run()
{
    Camera_thread_flag = false;

    // 链接PLC
    if (!connectPLC())
    {
        // emit finishedthread();
        // return;
    }

    emit sendQStringtoMain("loading AI model...");
    QSettings settings(iniFilePath, QSettings::IniFormat);
    settings.beginGroup("Model");
    QString modelPath = settings.value("modelPath").toString();
    settings.endGroup();
    qDebug() << "modelPath: " << modelPath;
    YoloV8Config config;
    config.probabilityThreshold = probabilityThreshold;
    try
    {
        yoloV8 = new YoloV8(modelPath.replace("/", "\\").toStdString(), config); // 加载深度学习模型
        emit sendQStringtoMain("load AI model success");
    }
    catch (const std::exception &e)
    {
        emit sendQStringtoMain(QString("Failed to load AI model: %1").arg(e.what()));
        emit finishedthread();
        return;
    }
    catch (...)
    {
        emit sendQStringtoMain("Failed to load AI model: Unknown error!");
        emit finishedthread();
        return;
    }

    // 设置检测区域ROI
    yoloV8->enableROIDetection(roiDetectionEnabled);
    yoloV8->setDetectionROI(cv::Rect(roi_x, roi_y, roi_w, roi_h));
    yoloV8->setRoiColor(roi_color);
    yoloV8->setRoiOpacity(roi_opacity);
    yoloV8->setRoiLineWidth(roi_line_width);
    yoloV8->enableLuosiROI(useLuosiROI);
    yoloV8->setLuosiROIs(luosiROIs);

    // 读取当前激活相机的配置
    settings.beginGroup("Camera");
    int activeCamera = settings.value("active").toInt();
    QString camPrefix = QString("%1_").arg(activeCamera);
    m_cameraMode = static_cast<CameraMode>(settings.value(camPrefix + "mode").toInt());
    QString videoPath = settings.value(camPrefix + "videoPath").toString();
    QString cameraIp = settings.value(camPrefix + "cameraIp").toString();
    int cameraPort = settings.value(camPrefix + "cameraPort").toInt();
    QString cameraUsername = settings.value(camPrefix + "cameraUsername").toString();
    QString cameraPassword = settings.value(camPrefix + "cameraPassword").toString();
    settings.endGroup();

    if (m_cameraMode == CAMERA_MODE_LOCAL_VIDEO)
    {
        // 本地视频模式
        emit sendQStringtoMain("Using local video mode...");
        if (!cap.open(videoPath.toStdString()))
        {
            emit sendQStringtoMain("Failed to open local video!");
            emit finishedthread();
            return;
        }
        emit sendQStringtoMain("Local video opened successfully");
    }
    else if (m_cameraMode == CAMERA_MODE_HCNET)
    {
        // 海康监控相机模式 (HCNetSDK)
        emit sendQStringtoMain("Using HCNetSDK camera mode...");

        // 清空图像队列（清除上次运行残留帧）
        {
            QMutexLocker locker(&queueMutex);
            std::queue<cv::Mat>().swap(Camera::gImage);
        }

        // 初始化
        NET_DVR_Init();
        // 设置连接时间与重连时间
        NET_DVR_SetConnectTime(2000, 1);
        NET_DVR_SetReconnect(10000, true);

        // 登录
        lpLoginInfo = {0};
        lpDeviceInfo = {0};

        std::string ip = cameraIp.toStdString();
        std::string username = cameraUsername.toStdString();
        std::string password = cameraPassword.toStdString();

        strcpy_s(lpLoginInfo.sDeviceAddress, ip.c_str());
        strcpy_s(lpLoginInfo.sUserName, username.c_str());
        strcpy_s(lpLoginInfo.sPassword, password.c_str());
        lpLoginInfo.wPort = cameraPort;
        lpLoginInfo.bUseAsynLogin = 0; // 同步登录方式

        lUserID = NET_DVR_Login_V40(&lpLoginInfo, &lpDeviceInfo);
        if (lUserID < 0)
        {
            DWORD dwErr = NET_DVR_GetLastError(); // 获取错误码
            std::cout << "注册失败！错误码: " << dwErr << std::endl;
            emit sendQStringtoMain(QString("register fail with camera! Error code: %1").arg(dwErr));
            emit finishedthread();
            return;
        }
        else
        {
            std::cout << "注册成功！" << std::endl;
            emit sendQStringtoMain("register success with camera!");
        }

        // 登录成功后，先校准设备时间
        NET_DVR_TIME struTimeCfg = {0};
        time_t now = time(NULL);
        struct tm localTime;
        localtime_s(&localTime, &now);

        struTimeCfg.dwYear = localTime.tm_year + 1900;
        struTimeCfg.dwMonth = localTime.tm_mon + 1;
        struTimeCfg.dwDay = localTime.tm_mday;
        struTimeCfg.dwHour = localTime.tm_hour;
        struTimeCfg.dwMinute = localTime.tm_min;
        struTimeCfg.dwSecond = localTime.tm_sec;

        BOOL bTimeRet = NET_DVR_SetDVRConfig(lUserID, NET_DVR_SET_TIMECORRECT, 0xFFFFFFFF, &struTimeCfg, sizeof(NET_DVR_TIME));

        if (!bTimeRet)
        {
            DWORD dwTimeErr = NET_DVR_GetLastError();
            std::cout << "校时失败！错误码: " << dwTimeErr << std::endl;
            emit sendQStringtoMain(QString("Time correction failed! Error code: %1").arg(dwTimeErr));
        }
        else
        {
            std::cout << "校时成功！" << std::endl;
            emit sendQStringtoMain("Time correction success!");
        }

        if (PlayM4_GetPort(&g_nPort)) // 获取播放库通道号
            if (PlayM4_SetStreamOpenMode(g_nPort, STREAME_REALTIME)) // 设置流模式
                if (PlayM4_OpenStream(g_nPort, NULL, 0, 1024 * 1024)) // 打开流
                    if (PlayM4_SetDecCallBackExMend(g_nPort, DecCBFun, NULL, 0, nUser))
                        if (PlayM4_Play(g_nPort, NULL))
                            std::cout << "success to set play mode" << std::endl;
                        else
                            std::cout << "fail to set play mode" << std::endl;
                    else
                        std::cout << "fail to set dec callback " << std::endl;
                else
                    std::cout << "fail to open stream" << std::endl;
            else
                std::cout << "fail to set stream open mode" << std::endl;
        else
            std::cout << "fail to get port" << std::endl;
        Sleep(1000); // 显示播放端口打开情况

        // 启动预览并设置回调数据流
        struPlayInfo = {0};
        struPlayInfo.hPlayWnd = NULL;  // 窗口句柄设为NULL，表示SDK不解码显示，只取原始码流
        struPlayInfo.lChannel = 1;     // Channel number 设备通道号
        struPlayInfo.dwStreamType = 0; // 码流类型：0-主码流，1-子码流，2-码流3...
        struPlayInfo.dwLinkMode = 0;   // 取流协议：0-TCP，1-UDP，2-多播，3-RTP，4-RTP/RTSP，5-RTSP/HTTP
        struPlayInfo.bBlocked = 0;     // 阻塞模式：0-非阻塞（立即返回），1-阻塞（失败时最多等待5秒，不适合轮询）

        qDebug() << "Camera" << id << "opened successfully";
        emit sendQStringtoMain("Camera " + QString::number(id) + " opened successfully");
        LONG lRealHandle = NET_DVR_RealPlay_V40(lUserID, &struPlayInfo, g_RealDataCallBack_V30, NULL); // 开始取流
        if (lRealHandle < 0)
        {
            DWORD dwErr = NET_DVR_GetLastError(); // 获取错误码
            std::cout << "预览失败！错误码: " << dwErr << std::endl;
            emit sendQStringtoMain(QString("RealPlay failed! Error code: %1").arg(dwErr));
            emit finishedthread();
            return;
        }
        else
        {
            std::cout << "预览成功！句柄: " << lRealHandle << std::endl;
            emit sendQStringtoMain("RealPlay started successfully");
        }
    }
    else if (m_cameraMode == CAMERA_MODE_MVCC)
    {
        // 海康工业相机模式 (MV_CC / MVS SDK)
        emit sendQStringtoMain("Using Hikvision Industrial Camera MV_CC mode...");
        if (!initMvcc())
        {
            emit finishedthread();
            return;
        }
    }

    keti_history.clear(); // 清空队列
    last_keti = 0; // 重置计数器
    resetDetectionState(); // 复位检测状态

    try
    {
        while (true)
        {
            QThread::msleep(30); // 延时
            if (Camera_thread_flag)
                break;
            if (m_cameraMode == CAMERA_MODE_LOCAL_VIDEO)
            {
                // 从本地视频读取帧
                cap >> BGR_image;
                if (BGR_image.empty())
                {
                    // 视频结束，循环播放
                    qDebug() << "Video ended, restarting...";
                    emit sendQStringtoMain("Video ended, restarting...");

                    // 重新打开视频文件
                    cap.release();
                    if (!cap.open(videoPath.toStdString()))
                    {
                        qDebug() << "Failed to reopen video!";
                        emit sendQStringtoMain("Failed to reopen video!");
                        break;
                    }
                    cap >> BGR_image;
                    if (BGR_image.empty())
                    {
                        qDebug() << "Still cannot read frame!";
                        continue;
                    }
                    qDebug() << "Video restarted successfully";
                }
            }
            else
            {
                // 从真实相机获取帧
                if (m_cameraMode == CAMERA_MODE_MVCC)
                {
                    if (!isMvccConnected())
                    {
                        reconnectMvcc();
                        QThread::msleep(3000);
                        continue;
                    }
                }
                QMutexLocker locker(&queueMutex);
                if (Camera::gImage.empty())
                    continue;
                BGR_image = Camera::gImage.front().clone();
                Camera::gImage.pop();
            }
            // 图像处理
            // 处理检测到的工序
            try
            {
                // 缩放原图
                if (m_scaleImage && !BGR_image.empty() && m_scaleWidth > 0 && m_scaleHeight > 0)
                {
                    cv::Mat scaled;
                    if (m_scaleKeepAspect)
                    {
                        // 等比例缩放：取宽高缩放比较小的，保证不超出目标尺寸
                        double scaleW = (double)m_scaleWidth / BGR_image.cols;
                        double scaleH = (double)m_scaleHeight / BGR_image.rows;
                        double scale = scaleW < scaleH ? scaleW : scaleH;
                        int newW = cvRound(BGR_image.cols * scale);
                        int newH = cvRound(BGR_image.rows * scale);
                        cv::resize(BGR_image, scaled, cv::Size(newW, newH), 0, 0, cv::INTER_AREA);
                    }
                    else
                    {
                        // 非等比例：直接拉伸到目标尺寸
                        cv::resize(BGR_image, scaled, cv::Size(m_scaleWidth, m_scaleHeight), 0, 0, cv::INTER_AREA);
                    }
                    BGR_image = scaled;
                }
                // 叠加时间戳
                if (m_showTimestamp)
                {
                    QDateTime now = QDateTime::currentDateTime();
                    static const QString weekdays[] = {QStringLiteral("日"), QStringLiteral("一"), QStringLiteral("二"), QStringLiteral("三"), QStringLiteral("四"), QStringLiteral("五"), QStringLiteral("六")};
                    QString ts = QStringLiteral("%1年%2月%3日 星期%4 %5")
                                     .arg(now.date().year())
                                     .arg(now.date().month(), 2, 10, QChar('0'))
                                     .arg(now.date().day(), 2, 10, QChar('0'))
                                     .arg(weekdays[now.date().dayOfWeek() % 7])
                                     .arg(now.time().toString("hh:mm:ss"));
                    QImage qimg = cvMat2QImage(BGR_image);
                    {
                        QPainter painter(&qimg);
                        QFont font("Microsoft YaHei", m_timestampFontSize);
                        painter.setPen(QColor(m_timestampColor));
                        painter.setFont(font);
                        painter.drawText(m_timestampX, m_timestampY, ts);
                    }
                    cv::Mat tmp(qimg.height(), qimg.width(), CV_8UC3, const_cast<uchar *>(qimg.bits()), qimg.bytesPerLine());
                    cv::cvtColor(tmp, BGR_image, cv::COLOR_RGB2BGR);
                }
                // 创建原图的副本进行处理，避免后续处理修改原图数据
                cv::Mat original_image = BGR_image.clone();
                // Run inference 推理
                // qDebug() << "run inference";
                const auto objects = yoloV8->detectObjects(BGR_image);
                // Draw the bounding boxes on the image
                yoloV8->drawObjectLabels(BGR_image, objects);
                std::vector<int> classCount = yoloV8->getclassnumer();
                int chilun_num = classCount[0];
                int keti_num = classCount[1];
                int luosi_num = classCount[2];
                // 使用螺丝ROI达标数量时，检测数取达标的螺丝ROI个数
                if (useLuosiROI && useLuosiReachedCount && !luosiROIs.empty())
                {
                    luosi_num = yoloV8->getLuosiReachedCount();
                }
                // 锁定模式：达标后锁存
                if (chilunLockMode && chilun_num >= CHILUN_NUM)
                    chilunLatched = true;
                if (luosiLockMode && luosi_num >= LUOSI_NUM)
                    luosiLatched = true;
                int chilun_display = chilunLockMode ? (chilunLatched ? CHILUN_NUM : chilun_num) : chilun_num;
                int luosi_display = luosiLockMode ? (luosiLatched ? LUOSI_NUM : luosi_num) : luosi_num;
                emit sendNumber(QString::number(chilun_display), QString::number(luosi_display));
                // 检查动作是否有做到了（瞬时动作可以消失）
                if (enableAction)
                    processActionDetection(yoloV8->getActionFlag());
                emit updateActionState(actionGroup);
                // 将当前帧的壳体检测结果添加到滑动窗口
                bool current_keti_detected = keti_num > 0;
                keti_history.push_back(current_keti_detected);
                // 保持滑动窗口大小为 KETI_WINDOW_SIZE
                if (keti_history.size() > KETI_WINDOW_SIZE)
                    keti_history.pop_front();
                // 计算滑动窗口中检测到壳体的帧数
                int keti_count = std::count(keti_history.begin(), keti_history.end(), true);
                // 根据阈值确定最终的壳体状态
                cur_keti = keti_count >= KETI_THRESHOLD ? 1 : 0;

                if (cur_keti > 0)
                {
                    if (chilun_num >= CHILUN_NUM)
                        chilun_flag = true;

                    if (luosi_num >= LUOSI_NUM)
                        luosi_flag = true;

                    cv::putText(BGR_image, chilun_flag ? "chilun OK" : "chilun miss", cv::Point(10, 190), cv::FONT_HERSHEY_SIMPLEX, 1, chilun_flag ? cv::Scalar(0, 255, 0) : cv::Scalar(0, 0, 255), 2);
                    cv::putText(BGR_image, luosi_flag ? "luosi OK" : "luosi miss", cv::Point(10, 240), cv::FONT_HERSHEY_SIMPLEX, 1, luosi_flag ? cv::Scalar(0, 255, 0) : cv::Scalar(0, 0, 255), 2);
                    int yPos = 290;
                    // 显示动作检测状态
                    if (enableAction && !enabledActions.isEmpty())
                    {
                        for (int i : enabledActions)
                        {
                            if (i < static_cast<int>(actionGroup.size()))
                            {
                                cv::putText(BGR_image, QString("A%1:%2").arg(i + 1).arg(actionGroup[i] ? "OK" : "NO").toStdString(),
                                            cv::Point(10, yPos), cv::FONT_HERSHEY_SIMPLEX, 1,
                                            actionGroup[i] ? cv::Scalar(0, 255, 0) : cv::Scalar(0, 0, 255), 2);
                                yPos += 30;
                            }
                        }
                    }
                    if (chilun_flag && luosi_flag && isActionsCompleted())
                    {
                        cv::putText(BGR_image, "ALL OK", cv::Point(10, yPos + 20), cv::FONT_HERSHEY_SIMPLEX, 1, cv::Scalar(0, 255, 0), 2);
                        // setD(2, 1); // 绿灯
                    }

                    emit updateLabelState(chilun_flag, luosi_flag, chilun_flag && luosi_flag); // 齿轮/螺丝/总体
                }

                if (cur_keti == 1 && last_keti == 0)
                {
                    if (videoSaveThread->isRecordEnabled())
                    {
                        currentVideoTimestamp = QDateTime::currentDateTime().toString("yyyyMMddhhmmss_zzz");
                        emit sigStartRecording(original_image, BGR_image, currentVideoTimestamp);
                        recording = true;
                    }
                    else
                        currentVideoTimestamp.clear();
                }

                if (!videoSaveThread->isRecordEnabled() && recording)
                {
                    emit sigStopRecording(false);
                    recording = false;
                }
                else if (recording)
                    emit sigWriteFrame(original_image, BGR_image);

                if (cur_keti == 0 && last_keti == 1)
                {
                    bool hasError = !chilun_flag || !luosi_flag || !isActionsCompleted();
                    if (hasError)
                    {
                        setD(0, 1); // PLC 报警

                        // 保存错误日志
                        QStringList errorDetails;
                        if (!chilun_flag)
                            errorDetails.append("chilun MISS");
                        if (!luosi_flag)
                            errorDetails.append("luosi MISS");
                        if (!isActionsCompleted())
                            errorDetails.append("actions NG");
                        QString logMsg = QString("ERROR | %1").arg(errorDetails.join(", "));
                        emit sigStopRecording(hasError);
                        recording = false;
                        if (saveErrorLogEnabled)
                            saveErrorLog(logMsg);
                    }
                    else
                    {
                        emit sigStopRecording(hasError);
                        recording = false;
                    }
                    emit updateStatistics(!hasError);
                }

                if (cur_keti == 0 && last_keti == 0)
                {
                    // keti消失，复位检测状态
                    resetDetectionState();
                }

                last_keti = cur_keti;
            }
            catch (const std::exception &e)
            {
                std::cerr << "Image processing exception: " << e.what() << std::endl;
                emit sendQStringtoMain(QString("Image processing exception: %1").arg(e.what()));
            }
            catch (...)
            {
                // 处理所有异常的逻辑
                std::cerr << "An unknown exception occurred during image processing." << std::endl;
                emit sendQStringtoMain("An unknown exception occurred during image processing.");
            }
            // cv::imshow("Camera", BGR_image);
            // cv::waitKey(1);
            QImage IMG = cvMat2QImage(BGR_image);
            emit sendQImgToAutoMain(IMG);
        }

        if (m_cameraMode == CAMERA_MODE_LOCAL_VIDEO)
        {
            // 本地视频模式清理
            cap.release();
        }
        else if (m_cameraMode == CAMERA_MODE_HCNET)
        {
            // 海康监控相机模式 (HCNetSDK) 清理
            NET_DVR_StopRealPlay(lUserID);
            if (g_nPort != -1)
            {
                PlayM4_Stop(g_nPort);
                PlayM4_CloseStream(g_nPort);
                PlayM4_FreePort(g_nPort);
                g_nPort = -1;
            }
            NET_DVR_Logout(lUserID);
            NET_DVR_Cleanup();
        }
        else if (m_cameraMode == CAMERA_MODE_MVCC)
        {
            // 海康工业相机模式 (MV_CC / MVS SDK) 清理
            cleanupMvcc();
        }

        emit finishedthread();
        emit sigStopRecording(false);
        recording = false;

        if (m_cameraMode == CAMERA_MODE_LOCAL_VIDEO)
            emit sendQStringtoMain("Local video closed");
        else if (m_cameraMode == CAMERA_MODE_HCNET)
            emit sendQStringtoMain("HCNetSDK camera closed");
        else if (m_cameraMode == CAMERA_MODE_MVCC)
            emit sendQStringtoMain("MVCC camera closed");
    }
    catch (std::exception &e)
    {
        qDebug() << "error info: " << e.what();
    }
    // 反初始化库
    // 销毁事件回调指针
}

bool Camera::connectPLC()
{
    // 从 INI 文件读取 PLC 配置
    QSettings settings(iniFilePath, QSettings::IniFormat);
    settings.beginGroup("PLC");
    QString plcIp = settings.value("plcIp").toString();
    int plcPort = settings.value("plcPort").toInt();
    settings.endGroup();

    // 如果已有连接，先断开
    if (ctx != NULL)
    {
        modbus_close(ctx);
        modbus_free(ctx);
        ctx = NULL;
    }

    // 创建 Modbus TCP 上下文
    ctx = modbus_new_tcp(plcIp.toStdString().c_str(), plcPort); // 西门子smart 200
    if (ctx == NULL)
    {
        QString errorMsg = QString("PLC context creation failed (%1:%2)").arg(plcIp).arg(plcPort);
        qDebug() << errorMsg;
        emit sendQStringtoMain(errorMsg);
        emit send_connectstate(false);
        return false;
    }

    // 连接到 Modbus 服务器
    if (modbus_connect(ctx) == -1)
    {
        QString errorMsg = QString("PLC connection failed (%1:%2)").arg(plcIp).arg(plcPort);
        qDebug() << errorMsg;
        modbus_free(ctx);
        ctx = NULL;

        emit sendQStringtoMain(errorMsg);
        emit send_connectstate(false);
        return false;
    }
    else
    {
        emit sendQStringtoMain(QString("PLC connected successfully (%1:%2)").arg(plcIp).arg(plcPort));
        emit send_connectstate(true);
        return true;
    }
}

void Camera::disconnectPLC()
{
    if (ctx != NULL)
    {
        modbus_close(ctx);
        modbus_free(ctx);
        ctx = NULL;

        emit sendQStringtoMain("disconnect from plc success");
        qDebug() << "disconnect from plc success";
    }
    else
    {
        qDebug() << "plc already disconnected";
        emit sendQStringtoMain("plc already disconnected");
    }
    emit send_connectstate(false);
}

bool Camera::initMvcc()
{
    Camera::m_mvccDeviceLost = false;
    int nRet = MV_OK;

    QSettings settings(iniFilePath, QSettings::IniFormat);
    settings.beginGroup("Camera");
    int activeCamera = settings.value("active").toInt();
    QString mvccPrefix = QString("%1_").arg(activeCamera);
    QString mvccSerialNumber = settings.value(mvccPrefix + "mvccSerialNumber").toString();
    QString mvccIp = settings.value(mvccPrefix + "mvccIp").toString();
    settings.endGroup();

    // 清空图像队列（清除上次运行残留帧）
    {
        QMutexLocker locker(&queueMutex);
        std::queue<cv::Mat>().swap(Camera::gImage);
    }

    // 枚举设备
    MV_CC_DEVICE_INFO_LIST stDeviceList;
    memset(&stDeviceList, 0, sizeof(MV_CC_DEVICE_INFO_LIST));
    nRet = MV_CC_EnumDevices(MV_GIGE_DEVICE | MV_USB_DEVICE, &stDeviceList);
    if (nRet != MV_OK || stDeviceList.nDeviceNum == 0)
    {
        emit sendQStringtoMain(QString("MVCC EnumDevices fail or no device! nRet [0x%1]").arg(nRet, 0, 16));
        return false;
    }
    qDebug() << "MVCC found" << stDeviceList.nDeviceNum << "device(s)";

    // 构造目标设备信息
    MV_CC_DEVICE_INFO stDevInfo = {0};
    bool deviceFound = false;

    if (!mvccSerialNumber.isEmpty())
    {
        // 按序列号匹配
        for (unsigned int i = 0; i < stDeviceList.nDeviceNum; ++i)
        {
            MV_CC_DEVICE_INFO *pDevInfo = stDeviceList.pDeviceInfo[i];
            if (pDevInfo->nTLayerType == MV_GIGE_DEVICE)
            {
                QString sn = QString::fromUtf8(reinterpret_cast<const char *>(pDevInfo->SpecialInfo.stGigEInfo.chSerialNumber));
                if (sn == mvccSerialNumber)
                {
                    stDevInfo = *pDevInfo;
                    deviceFound = true;
                    break;
                }
            }
            else if (pDevInfo->nTLayerType == MV_USB_DEVICE)
            {
                QString sn = QString::fromUtf8(reinterpret_cast<const char *>(pDevInfo->SpecialInfo.stUsb3VInfo.chSerialNumber));
                if (sn == mvccSerialNumber)
                {
                    stDevInfo = *pDevInfo;
                    deviceFound = true;
                    break;
                }
            }
        }
    }
    else if (!mvccIp.isEmpty())
    {
        // 按IP匹配 (仅GigE)
        auto parseIP = [](const QString &ip) -> unsigned int
        {
            QStringList parts = ip.split(".");
            if (parts.size() != 4)
                return 0;
            return (parts[0].toUInt() << 24) | (parts[1].toUInt() << 16) | (parts[2].toUInt() << 8) | parts[3].toUInt();
        };
        unsigned int targetIp = parseIP(mvccIp);
        for (unsigned int i = 0; i < stDeviceList.nDeviceNum; ++i)
        {
            MV_CC_DEVICE_INFO *pDevInfo = stDeviceList.pDeviceInfo[i];
            if (pDevInfo->nTLayerType == MV_GIGE_DEVICE && pDevInfo->SpecialInfo.stGigEInfo.nCurrentIp == targetIp)
            {
                stDevInfo = *pDevInfo;
                deviceFound = true;
                break;
            }
        }
    }

    if (!deviceFound)
    {
        // 未找到匹配设备
        emit sendQStringtoMain("MVCC no matching device found, please check mvccSerialNumber or mvccIp in config");
        return false;
    }

    // 创建句柄
    nRet = MV_CC_CreateHandle(&m_mvccHandle, &stDevInfo);
    if (nRet != MV_OK)
    {
        emit sendQStringtoMain(QString("MVCC CreateHandle fail! nRet [0x%1]").arg(nRet, 0, 16));
        return false;
    }

    // 优化 GigE 包大小（必须在 OpenDevice 之前）
    if (stDevInfo.nTLayerType == MV_GIGE_DEVICE)
    {
        int nPacketSize = MV_CC_GetOptimalPacketSize(m_mvccHandle);
        if (nPacketSize > 0)
            MV_CC_SetIntValue(m_mvccHandle, "GevSCPSPacketSize", nPacketSize);
    }

    // 打开设备
    nRet = MV_CC_OpenDevice(m_mvccHandle);
    if (nRet != MV_OK)
    {
        emit sendQStringtoMain(QString("MVCC OpenDevice fail! nRet [0x%1]").arg(nRet, 0, 16));
        MV_CC_DestroyHandle(m_mvccHandle);
        m_mvccHandle = NULL;
        return false;
    }
    emit sendQStringtoMain("MVCC device opened successfully");

    // 设置触发模式为连续采集 (off)
    nRet = MV_CC_SetEnumValue(m_mvccHandle, "TriggerMode", MV_TRIGGER_MODE_OFF);
    if (nRet != MV_OK)
        qDebug() << QString("MVCC Set TriggerMode=Off warn nRet [0x%1]").arg(nRet, 0, 16);

    // 注册图像回调
    nRet = MV_CC_RegisterImageCallBackEx(m_mvccHandle, &Camera::MvccImageCallBack, nullptr);
    if (nRet != MV_OK)
    {
        emit sendQStringtoMain(QString("MVCC RegisterImageCallBack fail! nRet [0x%1]").arg(nRet, 0, 16));
        MV_CC_CloseDevice(m_mvccHandle);
        MV_CC_DestroyHandle(m_mvccHandle);
        m_mvccHandle = NULL;
        return false;
    }

    // 注册异常消息回调（含设备掉线通知）
    MV_CC_RegisterExceptionCallBack(m_mvccHandle, &Camera::MvccExceptionCallBack, nullptr);

    // 开始取流
    nRet = MV_CC_StartGrabbing(m_mvccHandle);
    if (nRet != MV_OK)
    {
        emit sendQStringtoMain(QString("MVCC StartGrabbing fail! nRet [0x%1]").arg(nRet, 0, 16));
        MV_CC_CloseDevice(m_mvccHandle);
        MV_CC_DestroyHandle(m_mvccHandle);
        m_mvccHandle = NULL;
        return false;
    }
    emit sendQStringtoMain("MVCC StartGrabbing success");
    return true;
}

void Camera::cleanupMvcc()
{
    if (m_mvccHandle != NULL)
    {
        MV_CC_StopGrabbing(m_mvccHandle);
        MV_CC_RegisterImageCallBackEx(m_mvccHandle, NULL, NULL);
        MV_CC_RegisterExceptionCallBack(m_mvccHandle, NULL, NULL);
        MV_CC_CloseDevice(m_mvccHandle);
        MV_CC_DestroyHandle(m_mvccHandle);
        m_mvccHandle = NULL;
    }
}

bool Camera::isMvccConnected()
{
    if (m_mvccHandle == NULL)
    {
        qDebug() << "MVCC isMvccConnected: handle is NULL";
        return false;
    }

    if (Camera::m_mvccDeviceLost)
    {
        qDebug() << "MVCC isMvccConnected: device lost flag set";
        return false;
    }

    return true;
}

bool Camera::reconnectMvcc()
{
    emit sendQStringtoMain("MVCC reconnecting...");
    cleanupMvcc();
    if (!initMvcc())
    {
        emit sendQStringtoMain("MVCC reconnect failed, will retry on next check");
        return false;
    }
    emit sendQStringtoMain("MVCC reconnected successfully");
    return true;
}

void Camera::resetDetectionState()
{
    chilun_flag = luosi_flag = false;
    actionGroup = {false, false, false, false, false};
    emit updateLabelState(false, false, false); // 齿轮/螺丝/总体
    chilunLatched = false;
    luosiLatched = false;
    if (yoloV8)
        yoloV8->resetLuosiROILatched();
    // 复位PLC输出(让PLC自己复位)
    // setD(0, 0); // 复位报警
    // setD(2, 0); // 复位绿灯
}

void Camera::setProbabilityThreshold(float threshold)
{
    probabilityThreshold = threshold;
    if (yoloV8)
        yoloV8->setProbabilityThreshold(threshold);
}

void Camera::setNumberConfig(int chilunNum, int luosiNum, bool chilunLock, bool luosiLock)
{
    if (CHILUN_NUM != chilunNum || LUOSI_NUM != luosiNum || chilunLockMode != chilunLock || luosiLockMode != luosiLock)
    {
        chilunLatched = false;
        luosiLatched = false;
        chilun_flag = false;
        luosi_flag = false;
    }
    CHILUN_NUM = chilunNum;
    LUOSI_NUM = luosiNum;
    chilunLockMode = chilunLock;
    luosiLockMode = luosiLock;
}

void Camera::setScaleImage(bool enable)
{
    m_scaleImage = enable;
}

void Camera::setScaleWidth(int w)
{
    m_scaleWidth = w;
}

void Camera::setScaleHeight(int h)
{
    m_scaleHeight = h;
}

void Camera::setScaleKeepAspect(bool keep)
{
    m_scaleKeepAspect = keep;
}

void Camera::setShowTimestamp(bool enable)
{
    m_showTimestamp = enable;
}

void Camera::setTimestampFontSize(int size)
{
    m_timestampFontSize = size;
}

void Camera::setTimestampColor(const QString &color)
{
    m_timestampColor = color;
}

void Camera::setTimestampPos(int x, int y)
{
    m_timestampX = x;
    m_timestampY = y;
}

void Camera::enableROIDetection(bool enable)
{
    roiDetectionEnabled = enable;
    if (yoloV8)
        yoloV8->enableROIDetection(enable);
}

void Camera::setRoiX(int x)
{
    roi_x = x;
    if (yoloV8)
        yoloV8->setDetectionROI(cv::Rect(roi_x, roi_y, roi_w, roi_h));
}

void Camera::setRoiY(int y)
{
    roi_y = y;
    if (yoloV8)
        yoloV8->setDetectionROI(cv::Rect(roi_x, roi_y, roi_w, roi_h));
}

void Camera::setRoiW(int w)
{
    roi_w = w;
    if (yoloV8)
        yoloV8->setDetectionROI(cv::Rect(roi_x, roi_y, roi_w, roi_h));
}

void Camera::setRoiH(int h)
{
    roi_h = h;
    if (yoloV8)
        yoloV8->setDetectionROI(cv::Rect(roi_x, roi_y, roi_w, roi_h));
}

void Camera::setRoiColor(QString color)
{
    roi_color = color;
    if (yoloV8)
        yoloV8->setRoiColor(color);
}

void Camera::setRoiOpacity(float opacity)
{
    roi_opacity = opacity;
    if (yoloV8)
        yoloV8->setRoiOpacity(opacity);
}

void Camera::setRoiLineWidth(int lineWidth)
{
    roi_line_width = lineWidth;
    if (yoloV8)
        yoloV8->setRoiLineWidth(lineWidth);
}

void Camera::enableLuosiROI(bool enable)
{
    useLuosiROI = enable;
    if (yoloV8)
        yoloV8->enableLuosiROI(enable);
}

void Camera::setLuosiUseReachedCount(bool enable)
{
    useLuosiReachedCount = enable;
}

void Camera::setLuosiROIs(const QList<LuosiROIConfig> &rois)
{
    luosiROIs.clear();
    for (const auto &cfg : rois)
    {
        LuosiROI r;
        r.enabled = cfg.enabled;
        r.rect = cv::Rect(cfg.rect.x(), cfg.rect.y(), cfg.rect.width(), cfg.rect.height());
        r.color = cv::Scalar(cfg.color.blue(), cfg.color.green(), cfg.color.red());
        r.opacity = cfg.opacity;
        r.lineWidth = cfg.lineWidth;
        r.targetNum = cfg.targetNum;
        r.lockReached = cfg.lockReached;
        luosiROIs.push_back(r);
    }
    if (yoloV8)
        yoloV8->setLuosiROIs(luosiROIs);
}

void Camera::processActionDetection(const std::vector<bool> &actions)
{
    if (!enabledActions.isEmpty() && !orderedActions.isEmpty())
    {
        // ===== 顺序检测模式 =====
        // 收集所有检测到的动作
        QVector<int> detected;
        for (int i = 0; i < static_cast<int>(actions.size()); i++)
        {
            if (actions[i])
                detected.append(i);
        }

        if (!detected.isEmpty())
        {
            // 1. 处理顺序列表中的动作（取最靠前的位置）
            int bestPos = -1, bestAction = -1;
            for (int action : detected)
            {
                int pos = orderedActions.indexOf(action);
                if (pos >= 0 && (bestPos == -1 || pos < bestPos))
                {
                    bestPos = pos;
                    bestAction = action;
                }
            }
            if (bestAction >= 0 && (bestPos == 0 || actionGroup[orderedActions[bestPos - 1]]))
            {
                actionGroup[bestAction] = true;
            }

            // 2. 处理其他启用的动作（不在顺序列表中，无顺序要求）
            for (int action : detected)
            {
                if (!orderedActions.contains(action) && enabledActions.contains(action))
                {
                    actionGroup[action] = true;
                }
            }
        }
    }
    else
    {
        // ===== 非顺序检测模式 =====
        // 检测所有启用的动作
        for (int i : enabledActions)
        {
            if (i < static_cast<int>(actions.size()) && actions[i])
            {
                actionGroup[i] = true;
            }
        }
    }
}

void Camera::setActionConfig(bool pEnableAction, const QVector<int> &pEnabledActions, bool pIncludeActionInResult, const QVector<int> &pOrderedActions)
{
    enableAction = pEnableAction;
    enabledActions = pEnabledActions;
    includeActionInResult = pIncludeActionInResult;
    orderedActions = pOrderedActions;
}

bool Camera::isActionsCompleted()
{
    if (enableAction && !enabledActions.isEmpty() && includeActionInResult)
    {
        for (int i : enabledActions)
        {
            if (i < static_cast<int>(actionGroup.size()) && !actionGroup[i])
                return false;
        }
    }
    return true;
}

void Camera::setRecordVideo(bool enable)
{
    videoSaveThread->setRecordVideo(enable);
}

void Camera::setSaveErrorVideo(bool enable)
{
    videoSaveThread->setSaveErrorVideo(enable);
}

void Camera::setForceSaveVideo(bool enable)
{
    videoSaveThread->setForceSaveVideo(enable);
}

void Camera::setSaveErrorLog(bool enable)
{
    saveErrorLogEnabled = enable;
}

void Camera::saveErrorLog(const QString &message)
{
    QFile file(baseVideoPath + "/error_log.txt");
    if (file.open(QIODevice::Append | QIODevice::Text))
    {
        QTextStream out(&file);
        QString ts = currentVideoTimestamp;
        if (ts.isEmpty())
            ts = QDateTime::currentDateTime().toString("yyyyMMddhhmmss_zzz");
        QString formattedTime = ts.mid(0, 4) + "-" + ts.mid(4, 2) + "-" + ts.mid(6, 2) + " " + ts.mid(8, 2) + ":" + ts.mid(10, 2) + ":" + ts.mid(12, 2) + "." + ts.mid(15, 3);
        out << formattedTime << " | " << message << "\n";
        file.close();
        emit refreshLogView();
    }
}

void Camera::setD(int address, int value)
{ // 设置16位D
    if (ctx == NULL)
    {
        emit sendQStringtoMain("Modbus context is NULL, skip write");
        return;
    }
    if (modbus_write_register(ctx, address, value) == -1)
    {
        emit sendQStringtoMain("Failed to write register: " + QString::number(address));
    }
    else
    {
        emit sendQStringtoMain("setD address: " + QString::number(address) + ", value is: " + QString::number(value));
    }
}

void Camera::set32D(int address, int32_t value)
{ // 设置32位D
    if (ctx == NULL)
    {
        emit sendQStringtoMain("Modbus context is NULL, skip write");
        return;
    }
    // 确保value在int32_t的范围内
    if (value < INT32_MIN || value > INT32_MAX)
    {
        std::cerr << "Value out of range for int32_t" << std::endl;
    }

    // 将32位整数分割为两个16位部分
    uint16_t high = static_cast<uint16_t>((value >> 16) & 0xFFFF); // 取高16位
    uint16_t low = static_cast<uint16_t>(value & 0xFFFF);          // 取低16位
    rc = modbus_write_register(ctx, address, low);
    rc = modbus_write_register(ctx, address + 1, high);
}

QImage Camera::cvMat2QImage(const cv::Mat &mat)
{
    // 检查Mat是否为空
    if (mat.empty())
    {
        qWarning() << "Input Mat is empty";
        return QImage();
    }

    // 8-bits unsigned, NO. OF CHANNELS = 1
    if (mat.type() == CV_8UC1)
    {
        QImage qimage(mat.cols, mat.rows, QImage::Format_Indexed8);
        // Set the color table (used to translate colour indexes to qRgb values)
        qimage.setColorCount(256);
        for (int i = 0; i < 256; i++)
        {
            qimage.setColor(i, qRgb(i, i, i));
        }
        // Copy input Mat
        uchar *pSrc = mat.data;
        for (int row = 0; row < mat.rows; row++)
        {
            uchar *pDest = qimage.scanLine(row);
            memcpy(pDest, pSrc, mat.cols);
            pSrc += mat.step;
        }
        return qimage.copy(); // 使用copy确保深拷贝
    }
    // 8-bits unsigned, NO. OF CHANNELS = 3
    else if (mat.type() == CV_8UC3)
    {
        // Copy input Mat
        const uchar *pSrc = (const uchar *)mat.data;
        // Create QImage with same dimensions as input Mat
        QImage image(pSrc, mat.cols, mat.rows, mat.step, QImage::Format_RGB888);
        return image.rgbSwapped().copy(); // 添加copy确保深拷贝
    }
    else if (mat.type() == CV_8UC4)
    {
        // Copy input Mat
        const uchar *pSrc = (const uchar *)mat.data;
        // Create QImage with same dimensions as input Mat
        QImage image(pSrc, mat.cols, mat.rows, mat.step, QImage::Format_ARGB32);
        return image.copy();
    }
    else
    {
        qWarning() << "Unsupported Mat type:" << mat.type();
        return QImage();
    }
}

void Camera::stop_camera()
{
    Camera_thread_flag = true;

    // 释放 Modbus 资源
    if (ctx != NULL)
    {
        modbus_close(ctx);
        modbus_free(ctx);
        ctx = NULL;
    }
}

void Camera::closeDevice()
{
    qDebug("Closed");
    emit finished();
}
