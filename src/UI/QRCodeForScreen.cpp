#include "QRCodeForScreen.h"

#include <chrono>
#include <thread>
#include <optional>

#include <QFuture>
#include <QtConcurrent/QtConcurrent>
#include <QThreadPool>
#include <ReadBarcode.h>
#include <BarcodeFormat.h>
#include <opencv2/opencv.hpp>

#include "ScreenScan.h"
#include "ScreenShotDXGI.hpp"

QRCodeForScreen::QRCodeForScreen(QObject* parent) :
    QThread(parent),
    m_stop(false)
{
    m_config = &ConfigDate::getInstance();
}

QRCodeForScreen::~QRCodeForScreen()
{
    if (!this->isInterruptionRequested())
    {
        m_stop.store(false);
    }
    this->requestInterruption();
    this->wait();
}

void QRCodeForScreen::setLoginInfo1(const std::string& uid, const std::string& mid, const std::string& token)
{
    this->uid = uid;
    this->stoken = token;
    this->mid = mid;
}

void QRCodeForScreen::setLoginInfo(const std::string& uid, const std::string& token, const std::string& name)
{
    this->uid = uid;
    this->stoken = token;
    this->m_name = name;
}

void QRCodeForScreen::LoginOfficial()
{
    QThreadPool threadPool;
    threadPool.setMaxThreadCount(threadNumber);
    std::mutex mtx;
    ScreenShotDXGI screenshotdxgi;
    int w{ 0 };
    int h{ 0 };
    // On laptops with hybrid graphics the display is often attached to the
    // integrated GPU while DXGI duplication is created on the discrete GPU,
    // so InitDupl/getFrame fail forever (the original crash). Fall back to
    // plain GDI screenshots, which always work on the primary display.
    bool useDxgi = screenshotdxgi.InitDevice() && screenshotdxgi.InitDupl(0, w, h) && w > 0 && h > 0;
    long mBufferSize = useDxgi ? w * h * 4 : 0;
    uint8_t* mBuffer = useDxgi ? new UCHAR[mBufferSize] : nullptr;
    std::optional<ScreenScan> gdi;
    int dxgiFailures = 0;
    while (m_stop.load())
    {
        cv::Mat img;
        if (useDxgi)
        {
            const int frameRet = screenshotdxgi.getFrame(100);
            if (frameRet == 2)
            {
                // No desktop change within 100ms. If the QR code is already
                // on a static screen this repeats forever, so after ~1s
                // switch to GDI which can capture a static screen.
                if (++dxgiFailures >= 10)
                {
                    useDxgi = false;
                }
                continue;
            }
            if (frameRet != 0 || !screenshotdxgi.copyFrameToBuffer(&mBuffer, mBufferSize))
            {
                screenshotdxgi.doneWithFrame();
                if (++dxgiFailures >= 5)
                {
                    useDxgi = false;
                }
                continue;
            }
            dxgiFailures = 0;
            img = cv::Mat(h, w, CV_8UC4, mBuffer).clone();
            screenshotdxgi.doneWithFrame();
        }
        else
        {
            if (!gdi)
            {
                gdi.emplace();
            }
            img = gdi->getScreenshot().clone();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (img.empty())
        {
            continue;
        }
#ifndef SHOW
        cv::imshow("Video_Stream", img);
        cv::waitKey(1);
#endif
        threadPool.tryStart([&, img = std::move(img)]() {
            auto result = ZXing::ReadBarcode({ img.data, img.cols, img.rows, ZXing::ImageFormat::BGRA, static_cast<int>(img.step) },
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
            setGameType[view]();
            const std::string_view ticket(qrcodeText.data() + qrcodeText.size() - 24, 24);
            if (lastTicket == ticket)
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
                        if (!continueLastLogin())
                        {
                            mtx.unlock();
                            return;
                        }
                    }
                    else
                    {
                        emit loginConfirm(gameType, true);
                    }
                }
                else
                {
                    // QR already used / expired: keep monitoring for the next one.
                    emit loginResults(ScanRet::FAILURE_1);
                    mtx.unlock();
                    return;
                }
                stop();
                mtx.unlock();
            }
        });
    }
    delete[] mBuffer;
}

void QRCodeForScreen::LoginBH3BiliBili()
{
    QThreadPool threadPool;
    threadPool.setMaxThreadCount(threadNumber);
    std::mutex mtx;
    ScreenShotDXGI screenshotdxgi;
    int w{ 0 };
    int h{ 0 };
    // On laptops with hybrid graphics the display is often attached to the
    // integrated GPU while DXGI duplication is created on the discrete GPU,
    // so InitDupl/getFrame fail forever (the original crash). Fall back to
    // plain GDI screenshots, which always work on the primary display.
    bool useDxgi = screenshotdxgi.InitDevice() && screenshotdxgi.InitDupl(0, w, h) && w > 0 && h > 0;
    long mBufferSize = useDxgi ? w * h * 4 : 0;
    uint8_t* mBuffer = useDxgi ? new UCHAR[mBufferSize] : nullptr;
    std::optional<ScreenScan> gdi;
    int dxgiFailures = 0;
    while (m_stop.load())
    {
        cv::Mat img;
        if (useDxgi)
        {
            const int frameRet = screenshotdxgi.getFrame(100);
            if (frameRet == 2)
            {
                // No desktop change within 100ms. If the QR code is already
                // on a static screen this repeats forever, so after ~1s
                // switch to GDI which can capture a static screen.
                if (++dxgiFailures >= 10)
                {
                    useDxgi = false;
                }
                continue;
            }
            if (frameRet != 0 || !screenshotdxgi.copyFrameToBuffer(&mBuffer, mBufferSize))
            {
                screenshotdxgi.doneWithFrame();
                if (++dxgiFailures >= 5)
                {
                    useDxgi = false;
                }
                continue;
            }
            dxgiFailures = 0;
            img = cv::Mat(h, w, CV_8UC4, mBuffer).clone();
            screenshotdxgi.doneWithFrame();
        }
        else
        {
            if (!gdi)
            {
                gdi.emplace();
            }
            img = gdi->getScreenshot().clone();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (img.empty())
        {
            continue;
        }
#ifndef SHOW
        cv::imshow("Video_Stream", img);
        cv::waitKey(1);
#endif
        threadPool.tryStart([&, img = std::move(img)]() {
            auto result = ZXing::ReadBarcode({ img.data, img.cols, img.rows, ZXing::ImageFormat::BGRA, static_cast<int>(img.step) },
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
                        if (!continueLastLogin())
                        {
                            mtx.unlock();
                            return;
                        }
                    }
                    else
                    {
                        emit loginConfirm(GameType::Honkai3_BiliBili, true);
                    }
                }
                else
                {
                    // QR already used / expired: keep monitoring for the next one.
                    emit loginResults(ScanRet::FAILURE_1);
                    mtx.unlock();
                    return;
                }
                stop();
                mtx.unlock();
            }
        });
    }
    delete[] mBuffer;
}

bool QRCodeForScreen::continueLastLogin()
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

void QRCodeForScreen::run()
{
    ret = ScanRet::UNKNOW;
    m_stop.store(true);
#ifndef SHOW
    cv::namedWindow("Video_Stream", cv::WINDOW_AUTOSIZE);
#endif
    switch (servertype)
    {
    case ServerType::Official:
        LoginOfficial();
        break;
    case ServerType::BH3_BiliBili:
        LoginBH3BiliBili();
        break;
    default:
        break;
    }
#ifndef SHOW
    cv::destroyWindow("Video_Stream");
#endif
}

void QRCodeForScreen::stop()
{
    m_stop.store(false);
}

void QRCodeForScreen::setServerType(const ServerType servertype)
{
    this->servertype = servertype;
}
