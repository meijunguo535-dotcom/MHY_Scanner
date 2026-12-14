#include "QRCodeForStream.h"

#include <string>
#include <string_view>
#include <chrono>

#include <ReadBarcode.h>
#include <BarcodeFormat.h>
#include <opencv2/opencv.hpp>

#include "MhyApi.hpp"

QRCodeForStream::QRCodeForStream(QObject* parent) :
    QThread(parent),
    pAvdictionary(nullptr),
    pAVFormatContext(nullptr),
    pSwsContext(nullptr),
    pAVFrame(nullptr),
    pAVPacket(nullptr),
    pAVCodecContext(nullptr),
    m_stop(false),
    servertype(ServerType::Official)

{
    av_log_set_level(AV_LOG_FATAL);
    m_config = &(ConfigDate::getInstance());
}

QRCodeForStream::~QRCodeForStream()
{
    if (!this->isInterruptionRequested())
    {
        m_stop.store(false);
    }
    this->requestInterruption();
    this->wait();
}

void QRCodeForStream::setLoginInfo1(const std::string& uid, const std::string& mid, const std::string& token)
{
    this->uid = uid;
    this->stoken = token;
    this->mid = mid;
}

void QRCodeForStream::setLoginInfo(const std::string_view uid, const std::string_view stoken, const std::string& name)
{
    this->uid = uid;
    this->stoken = stoken;
    this->m_name = name;
}

void QRCodeForStream::setServerType(const ServerType servertype)
{
    this->servertype = servertype;
}

void QRCodeForStream::LoginOfficial()
{
    while (m_stop.load())
    {
        if (av_read_frame(pAVFormatContext, pAVPacket) < 0)
        {
            ret = ScanRet::LIVESTOP;
            break;
        }
        if (pAVPacket->stream_index != videoStreamIndex)
        {
            av_packet_unref(pAVPacket);
            continue;
        }
        avcodec_send_packet(pAVCodecContext, pAVPacket);
        if (pAVFrame == nullptr)
        {
            std::cerr << "Error allocating frame" << std::endl;
            ret = ScanRet::LIVESTOP;
            break;
        }
        while (avcodec_receive_frame(pAVCodecContext, pAVFrame) == 0)
        {
            // Drop frames instead of queueing them: decoding must stay at the
            // live edge. Only submit a QR scan when the previous one finished
            // and at most ~14 times per second.
            const long long nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count();
            if (m_scanBusy.load() || nowMs - m_lastScanMs.load() < 70)
            {
                continue;
            }
            // QR codes only need luminance. Copying the Y plane avoids a
            // full-frame BGR conversion on every frame (the old bottleneck).
            cv::Mat img;
            if (pAVFrame->format == AV_PIX_FMT_YUV420P || pAVFrame->format == AV_PIX_FMT_YUVJ420P ||
                pAVFrame->format == AV_PIX_FMT_NV12)
            {
                img = cv::Mat(pAVFrame->height, pAVFrame->width, CV_8UC1,
                              pAVFrame->data[0], pAVFrame->linesize[0])
                          .clone();
            }
            else
            {
                img.create(videoStreamHeight, videoStreamWidth, CV_8UC1);
                uint8_t* dstData[1] = { img.data };
                const int dstLinesize[1] = { static_cast<int>(img.step) };
                sws_scale(pSwsContext, pAVFrame->data, pAVFrame->linesize, 0, pAVFrame->height,
                          dstData, dstLinesize);
            }
            m_lastScanMs.store(nowMs);
            m_scanBusy.store(true);
#ifndef SHOW
            cv::imshow("Video_Stream", img);
            cv::waitKey(1);
#endif
            const bool started = threadPool.tryStart([&, img = std::move(img)]() {
                struct BusyGuard
                {
                    std::atomic<bool>& flag;
                    ~BusyGuard() { flag.store(false); }
                } busyGuard{ m_scanBusy };
                auto result = ZXing::ReadBarcode({ img.data, img.cols, img.rows, ZXing::ImageFormat::Lum, static_cast<int>(img.step) },
                                                 ZXing::ReaderOptions()
                                                     .setFormats(ZXing::BarcodeFormat::QRCode)
                                                     .setBinarizer(ZXing::Binarizer::FixedThreshold));
                const std::string& qrcodeText = result.text();
                if (qrcodeText.size() < 85)
                {
                    return;
                }
                std::string_view view(qrcodeText.c_str() + 79, 3);
                if (!setGameType.contains(view))
                {
                    return;
                }
                const std::string_view ticket(qrcodeText.c_str() + qrcodeText.size() - 24, 24);
                setGameType[view]();
                if (lastTicket == ticket)
                {
                    return;
                }
                if (m_failedTicket == ticket &&
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                            .count() -
                            m_failedAtMs <
                        2000)
                {
                    return;
                }
                if (mtx.try_lock())
                {
                    if (!m_stop.load())
                    {
                        mtx.unlock();
                        return;
                    }
                    std::string pUrl = PandaScanQRCode(scanUrl.data(), ticket, gameType);
                    if (!pUrl.empty())
                    {
                        passportUrl = pUrl;
                        lastTicket = ticket;
                        nlohmann::json config = nlohmann::json::parse(m_config->getConfig());
                        if (config["auto_login"])
                        {
                            if (continueLastLogin())
                            {
                                stop();
                            }
                            // confirm failed: keep monitoring for the next QR
                        }
                        else
                        {
                            Q_EMIT loginConfirm(gameType, false);
                            stop();
                        }
                    }
                    else
                    {
                        // Already used / expired QR: do not stop, do not block
                        // on a dialog. Remember it briefly so we do not hammer
                        // the API with the same ticket every frame.
                        m_failedTicket = ticket;
                        m_failedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count();
                        Q_EMIT loginResults(ScanRet::FAILURE_1);
                    }
                    mtx.unlock();
                }
            });
            if (!started)
            {
                m_scanBusy.store(false);
            }
        }
        av_frame_unref(pAVFrame);
        av_packet_unref(pAVPacket);
    }
}

void QRCodeForStream::LoginBH3BiliBili()
{
    while (m_stop.load())
    {
        if (av_read_frame(pAVFormatContext, pAVPacket) < 0)
        {
            ret = ScanRet::LIVESTOP;
            break;
        }
        if (pAVPacket->stream_index != videoStreamIndex)
        {
            av_packet_unref(pAVPacket);
            continue;
        }
        avcodec_send_packet(pAVCodecContext, pAVPacket);
        if (pAVFrame == nullptr)
        {
            std::cerr << "Error allocating frame" << std::endl;
            ret = ScanRet::LIVESTOP;
            break;
        }

        while (avcodec_receive_frame(pAVCodecContext, pAVFrame) == 0)
        {
            // Drop frames instead of queueing them: decoding must stay at the
            // live edge. Only submit a QR scan when the previous one finished
            // and at most ~14 times per second.
            const long long nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count();
            if (m_scanBusy.load() || nowMs - m_lastScanMs.load() < 70)
            {
                continue;
            }
            // QR codes only need luminance. Copying the Y plane avoids a
            // full-frame BGR conversion on every frame (the old bottleneck).
            cv::Mat img;
            if (pAVFrame->format == AV_PIX_FMT_YUV420P || pAVFrame->format == AV_PIX_FMT_YUVJ420P ||
                pAVFrame->format == AV_PIX_FMT_NV12)
            {
                img = cv::Mat(pAVFrame->height, pAVFrame->width, CV_8UC1,
                              pAVFrame->data[0], pAVFrame->linesize[0])
                          .clone();
            }
            else
            {
                img.create(videoStreamHeight, videoStreamWidth, CV_8UC1);
                uint8_t* dstData[1] = { img.data };
                const int dstLinesize[1] = { static_cast<int>(img.step) };
                sws_scale(pSwsContext, pAVFrame->data, pAVFrame->linesize, 0, pAVFrame->height,
                          dstData, dstLinesize);
            }
            m_lastScanMs.store(nowMs);
            m_scanBusy.store(true);
#ifndef SHOW
            cv::imshow("Video_Stream", img);
            cv::waitKey(1);
#endif
            const bool started = threadPool.tryStart([&, img = std::move(img)]() {
                struct BusyGuard
                {
                    std::atomic<bool>& flag;
                    ~BusyGuard() { flag.store(false); }
                } busyGuard{ m_scanBusy };
                auto result = ZXing::ReadBarcode({ img.data, img.cols, img.rows, ZXing::ImageFormat::Lum, static_cast<int>(img.step) },
                                                 ZXing::ReaderOptions()
                                                     .setFormats(ZXing::BarcodeFormat::QRCode)
                                                     .setBinarizer(ZXing::Binarizer::FixedThreshold));
                const std::string& qrcodeText = result.text();
                if (qrcodeText.size() < 85)
                {
                    return;
                }
                if (std::string_view view(qrcodeText.c_str() + 79, 3); view != "8F3")
                {
                    return;
                }
                const std::string& ticket = qrcodeText.substr(qrcodeText.length() - 24);
                if (lastTicket == ticket)
                {
                    return;
                }
                if (m_failedTicket == ticket &&
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                            .count() -
                            m_failedAtMs <
                        2000)
                {
                    return;
                }
                if (mtx.try_lock())
                {
                    if (!m_stop.load())
                    {
                        mtx.unlock();
                        return;
                    }
                    if (ret = scanCheck(ticket); ret == ScanRet::SUCCESS)
                    {
                        lastTicket = ticket;
                        nlohmann::json config = nlohmann::json::parse(m_config->getConfig());
                        if (config["auto_login"])
                        {
                            if (continueLastLogin())
                            {
                                stop();
                            }
                        }
                        else
                        {
                            Q_EMIT loginConfirm(GameType::Honkai3_BiliBili, false);
                            stop();
                        }
                    }
                    else
                    {
                        m_failedTicket = ticket;
                        m_failedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch())
                                           .count();
                        Q_EMIT loginResults(ret);
                    }
                    mtx.unlock();
                }
            });
            if (!started)
            {
                m_scanBusy.store(false);
            }
        }
        av_frame_unref(pAVFrame);
        av_packet_unref(pAVPacket);
    }
}

void QRCodeForStream::setStreamHW()
{
    videoStreamWidth = pAVCodecContext->width;
    videoStreamHeight = pAVCodecContext->height;
}

void QRCodeForStream::stop()
{
    m_stop.store(false);
}

void QRCodeForStream::setUrl(const std::string& url, const std::map<std::string, std::string> heard)
{
    streamUrl = url;
    for (const auto& it : heard)
    {
        av_dict_set(&pAvdictionary, it.first.c_str(), it.second.c_str(), 0);
    }
    // Stay at the live edge: no input buffering, minimal probing.
    av_dict_set(&pAvdictionary, "fflags", "nobuffer", 0);
    av_dict_set(&pAvdictionary, "flags", "low_delay", 0);
    av_dict_set(&pAvdictionary, "max_delay", "0", 0);
    av_dict_set(&pAvdictionary, "analyzeduration", "0", 0);
    av_dict_set(&pAvdictionary, "probesize", "32768", 0);
    av_dict_set(&pAvdictionary, "rw_timeout", "5000000", 0);
    av_dict_set(&pAvdictionary, "reconnect", "1", 0);
    av_dict_set(&pAvdictionary, "reconnect_streamed", "1", 0);
    av_dict_set(&pAvdictionary, "reconnect_delay_max", "2", 0);
}

auto QRCodeForStream::init() -> bool
{
    pAVFormatContext = avformat_alloc_context();
    if (avformat_open_input(&pAVFormatContext, streamUrl.c_str(), NULL, &pAvdictionary) != 0)
    {
        std::cerr << "Error opening input file" << std::endl;
        return false;
    }
    if (avformat_find_stream_info(pAVFormatContext, NULL) < 0)
    {
        std::cerr << "Error finding stream information" << std::endl;
        return false;
    }
    AVStream* videoStream = nullptr;
    for (int i = 0; i < pAVFormatContext->nb_streams; i++)
    {
        if (pAVFormatContext->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
        {
            videoStream = pAVFormatContext->streams[i];
            break;
        }
    }
    if (videoStream == nullptr)
    {
        std::cerr << "No video stream found" << std::endl;
        return false;
    }
    videoStreamIndex = videoStream->index;
    const AVCodec* decoder{ avcodec_find_decoder(videoStream->codecpar->codec_id) };
    if (decoder == nullptr)
    {
        std::cerr << "Codec not found" << std::endl;
        return false;
    }
    pAVCodecContext = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(pAVCodecContext, videoStream->codecpar);
    pAVCodecContext->flags |= AV_CODEC_FLAG_LOW_DELAY;
    pAVCodecContext->thread_count = 2;
    pAVCodecContext->thread_type = FF_THREAD_SLICE;
    if (avcodec_open2(pAVCodecContext, decoder, NULL) < 0)
    {
        std::cerr << "Error opening codec" << std::endl;
        return false;
    }
    setStreamHW();
    pSwsContext = sws_getContext(
        pAVCodecContext->width, pAVCodecContext->height, pAVCodecContext->pix_fmt,
        videoStreamWidth, videoStreamHeight, AV_PIX_FMT_GRAY8, SWS_FAST_BILINEAR, NULL, NULL, NULL);
    pAVPacket = av_packet_alloc();
    pAVFrame = av_frame_alloc();
    return true;
}

bool QRCodeForStream::continueLastLogin()
{
    switch (servertype)
    {
        using enum ServerType;
    case Official:
    {
        if (!QRCodeLogin<QRLoginAction::Scan>(stoken, mid, passportUrl))
        {
            Q_EMIT loginResults(ScanRet::FAILURE_2);
            return false;
        }
        if (QRCodeLogin<QRLoginAction::Confirm>(stoken, mid, passportUrl))
        {
            Q_EMIT loginResults(ScanRet::SUCCESS);
            return true;
        }
        Q_EMIT loginResults(ScanRet::FAILURE_2);
        return false;
    }
    case BH3_BiliBili:
    {
        ret = scanConfirm(lastTicket, uid, stoken, m_name);
        Q_EMIT loginResults(ret);
        return ret == ScanRet::SUCCESS;
    }
    default:
        return false;
    }
}

void QRCodeForStream::run()
{
    threadPool.setMaxThreadCount(threadNumber);
    m_stop.store(true);
    ret = ScanRet::UNKNOW;
    //TODO 获取直播流地址放在这里
    if (init())
    {
#ifndef SHOW
        cv::namedWindow("Video_Stream", cv::WINDOW_AUTOSIZE);
        cv::resizeWindow("Video_Stream", videoStreamWidth / 2, videoStreamHeight / 2);
#endif
        switch (servertype)
        {
            using enum ServerType;
        case Official:
            LoginOfficial();
            break;
        case BH3_BiliBili:
            LoginBH3BiliBili();
            break;
        default:
            break;
        }
    }
    if (ret == ScanRet::LIVESTOP)
    {
        emit loginResults(ret);
    }
#ifndef SHOW
    cv::destroyWindow("Video_Stream");
#endif
    avformat_close_input(&pAVFormatContext);
    avcodec_free_context(&pAVCodecContext);
    sws_freeContext(pSwsContext);
    av_dict_free(&pAvdictionary);
    av_frame_free(&pAVFrame);
    av_packet_free(&pAVPacket);
    pAVFormatContext = nullptr;
    pAVCodecContext = nullptr;
    pSwsContext = nullptr;
    pAvdictionary = nullptr;
    pAVFrame = nullptr;
    pAVPacket = nullptr;
}