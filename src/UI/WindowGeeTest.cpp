#include "WindowGeeTest.h"

#include <iostream>
#include <format>

#ifdef __ANDROID__
#include <QMessageBox>
#endif

WindowGeeTest::WindowGeeTest(QWidget* parent) :
    QWidget(parent)
{
    setWindowFlags(Qt::Window);
    setFixedSize(QSize(400, 450));
    setWindowTitle("请完成验证");
}

WindowGeeTest::~WindowGeeTest()
{
#ifdef _WIN32
    if (webViewController)
    {
        webViewController->Close();
    }
#endif
}

void WindowGeeTest::closeEvent(QCloseEvent* event)
{
#ifdef _WIN32
    if (webViewController)
    {
        webViewController->Close();
    }
#endif
    QWidget::closeEvent(event);
}

void WindowGeeTest::Init(const std::wstring_view gt, const std::wstring_view challenge)
{
    constexpr std::wstring_view TemplateHtml{ LR"(
            <html>
                <head>
                    <title>GeeTest</title>
                    <style>
                        #geetest-div {{
                            align-items:center
                        }}
                    </style>
                </head>
                <body>
                    <div id="geetest-div"></div>
                </body>
                <script src="https://static.geetest.com/static/js/gt.0.5.2.js"></script>
                <script>
                    initGeetest(
                        {{
                            protocol: "https://",
                            gt: "{}",
                            challenge: "{}",
                            new_captcha: true,
                            product: 'bind',
                            api_server: 'api.geetest.com'
                        }},
                        function (captchaObj) {{
                            captchaObj.onReady(function () {{
                                captchaObj.verify();
                            }});
                            captchaObj.onSuccess(function () {{
                                var result = captchaObj.getValidate();
                                chrome.webview.postMessage(result);
                            }});
                        }}
                    );
              </script>
            </html>)" };
    indexHtml = std::format(TemplateHtml, gt, challenge);
}

void WindowGeeTest::showEvent(QShowEvent* event)
{
#ifdef __ANDROID__
    QMessageBox::warning(this, "提示", "当前平台暂不支持滑块验证，\n请使用扫码登录或Cookie登录。");
    close();
    return;
#else
#ifdef _WIN32
    CreateCoreWebView2EnvironmentWithOptions(
        nullptr, nullptr, nullptr,
        Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([this](HRESULT error, ICoreWebView2Environment* env) {
            if (!!error)
            {
                return error;
            }

            env->CreateCoreWebView2Controller(reinterpret_cast<HWND>(winId()),
                                              Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([this](HRESULT error, ICoreWebView2Controller* controller) {
                                                  if (!!error)
                                                  {
                                                      return error;
                                                  }
                                                  webViewController = controller;
                                                  webViewController->get_CoreWebView2(&webView);
                                                  webViewController->put_Bounds({ 0, 0, width(), height() });

                                                  webView->get_Settings(&settings);
                                                  settings->put_IsStatusBarEnabled(false);

                                                  webView->NavigateToString(indexHtml.c_str());

                                                  webView->add_NewWindowRequested(
                                                      Microsoft::WRL::Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                                          [this](ICoreWebView2* sender, ICoreWebView2NewWindowRequestedEventArgs* args) {
                                                              args->put_Handled(TRUE);
                                                              return S_OK;
                                                          })
                                                          .Get(),
                                                      &webResourceRequestedToken);

                                                  webView->add_WebMessageReceived(
                                                      Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                                          [this](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) {
                                                              LPWSTR message;
                                                              args->get_WebMessageAsJson(&message);
                                                              emit postMessage(QString::fromWCharArray(message));
                                                              CoTaskMemFree(message);
                                                              return S_OK;
                                                          })
                                                          .Get(),
                                                      &webResourceRequestedToken);
                                                  return S_OK;
                                              }).Get());
            return S_OK;
        }).Get());
#endif
#endif
    QWidget::showEvent(event);
}
