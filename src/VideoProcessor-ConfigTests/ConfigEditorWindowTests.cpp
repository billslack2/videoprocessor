#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>

#include "ConfigEditorWindow.h"
#include "../VideoProcessor-Config/FilmFiModeEditor.h"
#include "../VideoProcessor-Config/ToneChartPanel.h"
#include <QElapsedTimer>
#include <QImage>
#include <QDynamicPropertyChangeEvent>
#include <QThread>
#include "../VideoProcessor-Config/UpdatePanel.h"
#include "../VideoProcessor-Config/AdaptiveWorkspace.h"
#include "ConfigEditorCore.h"
#include "../VideoProcessor-Config/ProfileListController.h"
#include "VpTheme.h"
#include <ActiveProfileStatus.h>
#include <ConfigurationLiveApply.h>
#include <ConfigurationIdentity.h>
#include <ConfigurationRpcProtocol.h>
#include <RendererProfileConfig.h>
#include <RendererConfigView.h>

#include <QApplication>
#include <QAccessible>
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QRadioButton>
#include <QFontDatabase>
#include <QColor>
#include "../VideoProcessor-Config/InlineColorPicker.h"
#include <QToolButton>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QDynamicPropertyChangeEvent>
#include <QFile>
#include <QFileSystemWatcher>
#include <QFileInfo>
#include <QEventLoop>
#include <QFrame>
#include <QImage>
#include <QHeaderView>
#include <QGroupBox>
#include <QInputDialog>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QStyledItemDelegate>
#include <QListView>
#include <QMessageBox>
#include <QMenu>
#include <QFileDialog>
#include "../VideoProcessor-Config/ToneProfileFile.h"
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSet>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QVBoxLayout>
#include <QSlider>
#include <QStandardItemModel>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
QString testNameFilter;
int selectedTestsRun = 0;

WNDPROC testOwnerOriginalProcedure = nullptr;
HWND testAdvertisedEditor = nullptr;
bool testActivateOnAssociation = false;
bool testAssociationActivationAcknowledged = false;
uint32_t testPresentationTargetAcknowledgementSequence = 0;
HWND testPresentationTargetAcknowledgementEditor = nullptr;

void answerInputDialog(const QString& text);
void answerMessageBox(int result);

bool appearsAbove(HWND first, HWND second)
{
    for (HWND window = GetTopWindow(nullptr); window;
        window = GetWindow(window, GW_HWNDNEXT))
    {
        if (window == first) return true;
        if (window == second) return false;
    }
    return false;
}

struct ReverseCallbackFixture
{
    std::atomic<HWND> owner = nullptr;
    std::atomic<HWND> advertisedEditor = nullptr;
    std::atomic<bool> activationReturned = false;
    std::atomic<bool> activationAcknowledged = false;
    std::atomic<ULONGLONG> activationElapsedMs = 0;
};

struct ExternalZOrderFixture
{
    HWND owner = nullptr;
    HWND host = nullptr;
    bool hostBecameForeground = false;
};

LRESULT CALLBACK externalFixtureReceiverProcedure(HWND window, UINT message,
    WPARAM wParam, LPARAM lParam)
{
    auto* fixture = reinterpret_cast<ExternalZOrderFixture*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        fixture = static_cast<ExternalZOrderFixture*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(fixture));
    }
    static const UINT readyMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigTests.ZOrderFixture.Ready.v1");
    static const UINT foregroundMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigTests.ZOrderFixture.Foreground.v1");
    if (fixture && message == readyMessage)
    {
        fixture->owner = reinterpret_cast<HWND>(wParam);
        fixture->host = reinterpret_cast<HWND>(lParam);
        return 1;
    }
    if (fixture && message == foregroundMessage)
    {
        fixture->hostBecameForeground = wParam != 0;
        return 1;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

struct ExternalHostContext { HWND receiver = nullptr; };

BOOL CALLBACK collectMonitorRects(HMONITOR monitor, HDC, LPRECT, LPARAM data)
{
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info))
        reinterpret_cast<std::vector<RECT>*>(data)->push_back(info.rcMonitor);
    return TRUE;
}

LRESULT CALLBACK externalHostProcedure(HWND window, UINT message,
    WPARAM wParam, LPARAM lParam)
{
    auto* context = reinterpret_cast<ExternalHostContext*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        context = static_cast<ExternalHostContext*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(context));
    }
    static const UINT requestMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigTests.ZOrderFixture.RequestForeground.v1");
    if (context && message == requestMessage)
    {
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        const bool foregrounded = SetForegroundWindow(window) != FALSE &&
            GetForegroundWindow() == window;
        static const UINT foregroundMessage = RegisterWindowMessageW(
            L"VideoProcessor.ConfigTests.ZOrderFixture.Foreground.v1");
        PostMessageW(context->receiver, foregroundMessage, foregrounded, 0);
        return 1;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

int runExternalZOrderFixture(HWND receiver)
{
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = externalHostProcedure;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"VP.ConfigTests.ExternalHost.v1";
    RegisterClassW(&windowClass);
    ExternalHostContext context{ receiver };
    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, windowClass.lpszClassName,
        L"VP external owner", WS_OVERLAPPEDWINDOW, 0, 0, 320, 200,
        nullptr, nullptr, instance, &context);
    std::vector<RECT> monitors;
    EnumDisplayMonitors(nullptr, nullptr, collectMonitorRects,
        reinterpret_cast<LPARAM>(&monitors));
    RECT bounds{};
    if (!monitors.empty()) bounds = monitors[monitors.size() > 1 ? 1 : 0];
    else
    {
        bounds.right = GetSystemMetrics(SM_CXSCREEN);
        bounds.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    HWND host = CreateWindowExW(WS_EX_TOPMOST, windowClass.lpszClassName,
        L"VP external fullscreen host", WS_POPUP,
        bounds.left, bounds.top, bounds.right - bounds.left,
        bounds.bottom - bounds.top, nullptr, nullptr, instance, &context);
    if (!owner || !host) return 2;
    ShowWindow(owner, SW_SHOWNOACTIVATE);
    SetWindowPos(owner, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowPos(host, HWND_TOPMOST, bounds.left, bounds.top,
        bounds.right - bounds.left, bounds.bottom - bounds.top,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);
    static const UINT readyMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigTests.ZOrderFixture.Ready.v1");
    PostMessageW(receiver, readyMessage, reinterpret_cast<WPARAM>(owner),
        reinterpret_cast<LPARAM>(host));
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    DestroyWindow(host);
    DestroyWindow(owner);
    return 0;
}

LRESULT CALLBACK reverseCallbackOwnerProcedure(HWND window, UINT message,
    WPARAM wParam, LPARAM lParam)
{
    ReverseCallbackFixture* fixture = reinterpret_cast<ReverseCallbackFixture*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        fixture = static_cast<ReverseCallbackFixture*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(fixture));
    }
    static const UINT associationMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.Association.v1");
    if (fixture && message == associationMessage)
    {
        const HWND editor = reinterpret_cast<HWND>(lParam);
        fixture->advertisedEditor.store(editor);
        static const UINT activationMessage = RegisterWindowMessageW(
            L"VideoProcessor.ConfigEditor.Activate.v1");
        DWORD_PTR acknowledged = 0;
        const ULONGLONG start = GetTickCount64();
        const bool delivered = activationMessage && SendMessageTimeoutW(editor,
            activationMessage, wParam, reinterpret_cast<LPARAM>(window),
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &acknowledged);
        fixture->activationElapsedMs.store(GetTickCount64() - start);
        fixture->activationAcknowledged.store(delivered && acknowledged == 1);
        fixture->activationReturned.store(true);
        return 1;
    }
    if (message == WM_CLOSE)
    {
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY)
    {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK testOwnerProcedure(HWND window, UINT message,
    WPARAM wParam, LPARAM lParam)
{
    static const UINT associationMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.Association.v1");
	static const UINT presentationTargetAcknowledgementMessage =
		RegisterWindowMessageW(
			L"VideoProcessor.ConfigEditor.PresentationTargetAck.v2");
	if (message == presentationTargetAcknowledgementMessage)
	{
		testPresentationTargetAcknowledgementSequence =
			static_cast<uint32_t>(wParam);
		testPresentationTargetAcknowledgementEditor =
			reinterpret_cast<HWND>(lParam);
		return 1;
	}
    if (message == associationMessage)
    {
        const HWND editor = reinterpret_cast<HWND>(lParam);
        DWORD processId = 0;
        if (editor && IsWindow(editor))
            GetWindowThreadProcessId(editor, &processId);
        if (processId == static_cast<DWORD>(wParam))
        {
            testAdvertisedEditor = editor;
            if (testActivateOnAssociation)
            {
                testActivateOnAssociation = false;
                static const UINT activationMessage = RegisterWindowMessageW(
                    L"VideoProcessor.ConfigEditor.Activate.v1");
                DWORD_PTR acknowledged = 0;
                testAssociationActivationAcknowledged = activationMessage &&
                    SendMessageTimeoutW(editor, activationMessage, wParam,
                        reinterpret_cast<LPARAM>(window),
                        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &acknowledged) &&
                    acknowledged == 1;
            }
            return 1;
        }
        return 0;
    }
    return testOwnerOriginalProcedure ? CallWindowProcW(
        testOwnerOriginalProcedure, window, message, wParam, lParam) :
        DefWindowProcW(window, message, wParam, lParam);
}

QString repositoryPath(const QString& relative)
{
    QString source = QString::fromUtf8(__FILE__);
    source.replace(u'\\', u'/');
    const QString marker = QStringLiteral("/src/VideoProcessor-ConfigTests/ConfigEditorWindowTests.cpp");
    const qsizetype position = source.lastIndexOf(marker);
    if (position < 0) throw std::runtime_error("Cannot locate repository root");
    return source.left(position) + u'/' + relative;
}

QByteArray readBytes(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Cannot read test file");
    return file.readAll();
}

QString copyFixture(QTemporaryDir& directory)
{
    if (!directory.isValid()) throw std::runtime_error("Cannot create temporary directory");
    const QString destination = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    if (!QFile::copy(repositoryPath(QStringLiteral(
        "test-fixtures/deployed-VideoProcessor-20260807-current.cfg")), destination))
        throw std::runtime_error("Cannot copy deployed configuration fixture");

    // The checked-in fixture follows the repository's Windows line-ending
    // policy. These UI tests inspect precise multi-line snippets, so give each
    // disposable copy a stable line ending without changing the source fixture
    // or weakening the editor's separate preservation tests.
    QByteArray contents = readBytes(destination);
    contents.replace("\r\n", "\n");
    QFile normalized(destination);
    if (!normalized.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        normalized.write(contents) != contents.size())
        throw std::runtime_error("Cannot normalize configuration fixture");
    normalized.close();
    return destination;
}

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template <typename T>
T* requireControl(QObject& root, const QString& name)
{
    T* control = root.findChild<T*>(name);
    if (!control)
        throw std::runtime_error(QStringLiteral("Missing control: %1").arg(name).toStdString());
    return control;
}

void selectData(QComboBox* combo, const QString& value)
{
    int index = combo->findData(value, Qt::UserRole, Qt::MatchFixedString);
    if (index < 0)
    {
        combo->addItem(value, value);
        index = combo->count() - 1;
    }
    combo->setCurrentIndex(index);
    if (combo->isEditable()) combo->setEditText(value);
    QMetaObject::invokeMethod(combo, "activated", Qt::DirectConnection,
        Q_ARG(int, index));
    QCoreApplication::processEvents();
}

bool hasPendingConfigurationChanges(ConfigEditorWindow& window)
{
    return requireControl<QLabel>(window, QStringLiteral("configurationEffectSummary"))->text() !=
        QStringLiteral("No pending changes");
}

void save(ConfigEditorWindow& window)
{
    QCoreApplication::processEvents();
    QPushButton* button = requireControl<QPushButton>(window, QStringLiteral("applyConfiguration"));
    if (!hasPendingConfigurationChanges(window))
    {
        require(!button->isEnabled(), "Clean Apply was enabled");
        return;
    }
    require(button->isEnabled(), "Apply button was not enabled after an edit");
    button->click();
    QCoreApplication::processEvents();
    const QString status = requireControl<QLabel>(window, QStringLiteral("configurationStatus"))->text();
    require(status.startsWith(QStringLiteral("Changes saved")) ||
        status.startsWith(QStringLiteral("Configuration created safely")),
        (std::string("Apply did not save: ") + status.toStdString()).c_str());
    require(!button->isEnabled() && !hasPendingConfigurationChanges(window),
        "Apply did not disable after saving all pending settings");
}

void testSubtitleDiagnosticSurvivesConfigSaveAndReopen()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly), "Cannot create subtitle diagnostic fixture");
        file.write("[vprenderer]\nsdr_target_nits: 100\nsubtitle_bbox_test: true\n");
    }
    for (const char* white : { "120", "140" })
    {
        ConfigEditorWindow window(path, 0, true);
        requireControl<QLineEdit>(window, "config.vprenderer.sdr_target_nits")->setText(white);
        save(window);
        ConfigFile config;
        require(config.Load(path.toStdString()), "Saved subtitle config failed to reload");
        RendererProfileConfig::Model model;
        std::string error;
        require(RendererProfileConfig::Read(config, model, error), error.c_str());
        bool found = false;
        for (const auto& profile : model.profiles)
        {
            const auto setting = profile.second.settings.find("subtitle_bbox_test");
            if (setting != profile.second.settings.end())
            {
                require(setting->second == "true", "Config changed the subtitle diagnostic value");
                found = true;
            }
        }
        require(!found, "Legacy subtitle controls still affect renderer profiles");
    }
}

void testSubtitleCutPasteSurvivesConfigSaveAndReopen()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly), "Cannot create subtitle diagnostic fixture");
        file.write("[vprenderer]\nsdr_target_nits: 100\nsubtitle_cut_paste_test: true\n"
            "subtitle_cut_paste_background: dark_gray\nsubtitle_box_padding_sides: 60\n"
            "subtitle_box_padding_top: 40\nsubtitle_box_padding_bottom: 12\nsubtitle_move_inset: 20\n");
    }
    for (const char* white : { "120", "140" })
    {
        ConfigEditorWindow window(path, 0, true);
        requireControl<QLineEdit>(window, "config.vprenderer.sdr_target_nits")->setText(white);
        save(window);
        ConfigFile config;
        require(config.Load(path.toStdString()), "Saved subtitle config failed to reload");
        RendererProfileConfig::Model model;
        std::string error;
        require(RendererProfileConfig::Read(config, model, error), error.c_str());
        bool found = false;
        for (const auto& profile : model.profiles)
        {
            const auto setting = profile.second.settings.find("subtitle_cut_paste_test");
            if (setting != profile.second.settings.end())
            {
                require(setting->second == "true", "Config changed the subtitle diagnostic value");
                found = true;
            }
        }
        require(!found, "Legacy subtitle controls still affect renderer profiles");
        for (const auto& expected : std::map<std::string,std::string>{
            {"subtitle_cut_paste_background","dark_gray"}, {"subtitle_box_padding_sides","60"},
            {"subtitle_box_padding_top","40"}, {"subtitle_box_padding_bottom","12"},
            {"subtitle_move_inset","20"}})
        {
            bool preserved=false;
            for (const auto& profile : model.profiles) {
                const auto entry=profile.second.settings.find(expected.first);
                if(entry!=profile.second.settings.end()) {
                    require(entry->second==expected.second,"Config changed subtitle mode or geometry");
                    preserved=true;
                }
            }
            require(!preserved,"Legacy subtitle geometry still affects renderer profiles");
            require(readBytes(path).contains(QByteArray::fromStdString(expected.first+": "+expected.second)),"Ignored legacy configuration was not preserved");
        }
    }
}


namespace ChartWorkerTest {
std::atomic_int calls{0};
std::mutex sampleMutex;
std::map<double,int> samplesByTarget;
int targetCalls(double target) {
    std::lock_guard<std::mutex> lock(sampleMutex);return samplesByTarget[target];
}
std::atomic_bool blocked{false}, release{false}, colourBlocked{false}, releaseColour{false};
double toPq(double nits) { return nits/10000.0; }
double toNits(double pq) { return pq*10000.0; }
bool sample(const ToneCurveProvider::Request& request, ToneCurveProvider::Result& result, std::wstring&) {
    ++calls;
    {std::lock_guard<std::mutex> lock(sampleMutex);++samplesByTarget[request.targetNits];}
    if(request.targetNits==101||request.targetNits==104) {
        blocked=true;
        for(int i=0;i<2000&&!release.load();++i) QThread::msleep(1);
    }
    result.profilePq=request.sourcePq;result.defaultPq=request.sourcePq;
    result.inputMaxPq=1;result.outputMaxPq=toPq(request.targetNits);
    result.scenePeakPq=toPq(request.scenePeakNits);result.kneePq=toPq(13);
    return true;
}
bool colour(const ToneCurveProvider::Request& request,bool,ToneCurveProvider::Gamut,
    const std::vector<ToneCurveProvider::ColourSample>& samples,
    std::vector<ToneCurveProvider::ColourPoint>& points,std::wstring&) {
    if(request.targetNits==105) {
        colourBlocked=true;
        for(int i=0;i<3000&&!releaseColour.load();++i)QThread::msleep(1);
    }
    points.resize(samples.size());for(auto& point:points){point.valid=true;point.u=.2;point.v=.4;}
    return true;
}
bool corners(ToneCurveProvider::Gamut,ToneCurveProvider::GamutCorners& out) {
    for(int i=0;i<4;++i){out.u[i]=.1*i;out.v[i]=.2*i;}return true;
}
struct Applied : QObject {
    std::vector<double> targets;
    bool eventFilter(QObject* object,QEvent* event) override {
        if(event->type()==QEvent::DynamicPropertyChange &&
            static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName()=="toneCharts.readyTargetNits")
            targets.push_back(object->property("toneCharts.readyTargetNits").toDouble());
        return false;
    }
};
struct Provider {
    ToneCurveProvider::Functions previous;
    Provider() {
        ToneChartWork::Service::Get().drain();
        previous=ToneCurveProvider::Registered();samplesByTarget.clear();calls=0;blocked=false;release=false;colourBlocked=false;releaseColour=false;
        ToneCurveProvider::Registered()={sample,toPq,toNits,colour,corners};
    }
    ~Provider(){release=true;releaseColour=true;ToneChartWork::Service::Get().drain();ToneCurveProvider::Registered()=previous;}
};
template<class F> bool wait(F condition) {
    QElapsedTimer timer;timer.start();
    while(!condition()&&timer.elapsed()<5000){QApplication::processEvents();QThread::msleep(1);}
    return condition();
}
}

void testToneChartsBackgroundWarmAndLatestRequest()
{
    ChartWorkerTest::Provider provider;
    QString selected="first";
    ToneCurveProvider::Request request;request.betaRenderer=true;request.targetNits=101;
    ToneChartPanel panel;
    ChartWorkerTest::Applied applied;panel.installEventFilter(&applied);
    panel.setCompareSources({
        []{return std::vector<std::pair<QString,QString>>{{"first","First"},{"second","Second"},{"third","Third"}};},
        [&]{return selected;},
        [&](const QString& section){auto value=request;value.targetNits=section=="first"?101:section=="second"?202:303;return value;},
        [&](const std::map<QString,QString>&){return request;}});
    QElapsedTimer timer;timer.start();panel.setRequest(request);
    require(timer.elapsed()<100,"Chart request blocks the UI while sampling");
    require(ChartWorkerTest::wait([]{return ChartWorkerTest::blocked.load();}),"Worker never started");
    selected="second";request.targetNits=202;panel.setRequest(request);
    require(!panel.property("toneCharts.readyTargetNits").isValid(),"Blocked result was applied early");
    ChartWorkerTest::release=true;
    require(ChartWorkerTest::wait([&]{return panel.property("toneCharts.readyTargetNits").toDouble()==202;}),
        "Latest profile was not applied after the blocked request");
    require(applied.targets==std::vector<double>{202},"An obsolete profile result was displayed");
    ToneChartWork::Service::Get().drain();
    const int calls=ChartWorkerTest::calls.load();
    require(calls==3,"Profiles were not warmed once each");
    selected="third";request.targetNits=303;panel.setRequest(request);
    require(ChartWorkerTest::wait([&]{return panel.property("toneCharts.readyTargetNits").toDouble()==303;}),
        "Warmed profile did not become ready");
    ToneChartWork::Service::Get().drain();
    require(ChartWorkerTest::calls==calls,"Selecting a warmed profile sampled the engine again");
    require(panel.property("toneCharts.readyGeneration")==panel.property("toneCharts.requestedGeneration"),
        "Stale chart generation is visible");
    std::cout<<"  background profiles sampled once: "<<calls<<std::endl;
}

void testToneChartsCloseWithWorkPending()
{
    ChartWorkerTest::Provider provider;
    auto panel=std::make_unique<ToneChartPanel>();
    ToneCurveProvider::Request request;request.betaRenderer=true;request.targetNits=104;
    panel->setRequest(request);
    require(ChartWorkerTest::wait([]{return ChartWorkerTest::blocked.load();}),"Worker never started");
    panel.reset();
    ChartWorkerTest::release=true;
    ToneChartWork::Service::Get().drain();QApplication::processEvents();
}

void testToneChartsStayInteractiveWhileUpdating()
{
    ChartWorkerTest::Provider provider;
    ToneChartPanel panel;panel.resize(1100,1100);panel.show();
    ToneCurveProvider::Request request;request.betaRenderer=true;request.targetNits=205;
    panel.setRequest(request);
    require(ChartWorkerTest::wait([&]{return panel.property("toneCharts.readyTargetNits").toDouble()==205;}),"Initial chart never appeared");
    QApplication::processEvents();
    auto* pages=requireControl<QStackedWidget>(panel,"toneChartsPages");
    const auto geometry=pages->geometry();
    request.targetNits=105;panel.setRequest(request);
    require(ChartWorkerTest::wait([]{return ChartWorkerTest::colourBlocked.load();}),"Colour worker never blocked");
    const auto generation=panel.property("toneCharts.requestedGeneration");
    for(int i=0;i<20;++i)panel.setRequest(request);
    require(panel.property("toneCharts.requestedGeneration")==generation,"Identical refreshes invalidate unfinished charts");
    QApplication::processEvents();
    require(pages->geometry()==geometry,"Background calculation moved the chart layout");
    auto* scene=requireControl<QPushButton>(panel,"toneCharts.scene.Bright");
    require(scene->isEnabled(),"Scene control disabled while worker is running");
    for(auto* label:panel.findChildren<QLabel*>())
        require(!label->isVisible()||!label->text().contains("Updating charts"),"A loading label is shown");
    scene->click();
    require(panel.property("toneCharts.requestedGeneration")!=generation,"Scene click was ignored during calculation");
    request.targetNits=206;panel.setRequest(request);
    ChartWorkerTest::releaseColour=true;
    require(ChartWorkerTest::wait([&]{return panel.property("toneCharts.readyTargetNits").toDouble()==206;}),"Latest edit never appeared after slow Colour calculation");
}

void testToneSliderDragPerformance()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create multi-profile drag fixture");
    file.write("[vprenderer.First]\nquality: high\n");
    for (int i=0;i<8;++i) file.write(QString("[vprenderer.Child%1]\nquality: high\n").arg(i).toUtf8());
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* slider = requireControl<QSlider>(window,"config.vprenderer.smoothing_period.slider");
    auto* edit = requireControl<QLineEdit>(window,"config.vprenderer.smoothing_period");
    int commits=0;
    QObject::connect(edit,&QLineEdit::textChanged,&window,[&] { ++commits; });
    slider->setSliderDown(true);
    QElapsedTimer elapsed;elapsed.start();
    for(int i=1;i<=200;++i) slider->setValue(i*4517);
    const qint64 dragMs=elapsed.elapsed();
    const int duringDrag=commits;
    const QString preview=edit->text();
    slider->setSliderDown(false);
    std::cout << "DRAG: 200 updates=" << dragMs << "ms; commits during=" << duringDrag << "; total=" << commits << std::endl;
    require(duringDrag==0 && commits==1,"Dragging must preview locally and commit exactly once on release");
    // Run the wall-clock benchmark explicitly on an idle machine. The full
    // suite still checks that dragging commits only once and persists the result.
    if (!testNameFilter.isEmpty())
        require(dragMs < 500, "Slider drag processing exceeded 2.5 ms per update");
    require(preview=="903" && edit->text()==preview,"Smoothing slider must use whole-frame increments and retain its preview");
    save(window);
    require(readBytes(path).contains("smoothing_period: 903"),"Release did not persist the final slider value");
    auto* low = requireControl<QLineEdit>(window,"config.vprenderer.scene_threshold_low");
    auto* high = requireControl<QLineEdit>(window,"config.vprenderer.scene_threshold_high");
    auto* lowSlider = requireControl<QSlider>(window,"config.vprenderer.scene_threshold_low.slider");
    auto* highSlider = requireControl<QSlider>(window,"config.vprenderer.scene_threshold_high.slider");
    lowSlider->setValue(1000000);
    require(low->text()=="2.99" && high->text()=="3", "Low slider crossed the high threshold");
    highSlider->setValue(0);
    require(high->text()=="0", "High slider lost the explicit Off detent");
    low->setText("100");
    highSlider->setValue(1000000);
    require(high->text()=="0", "High slider produced an invalid positive threshold above low=100");
    high->setText("3");
    lowSlider->setValue(0);
    lowSlider->setValue(1000000);
    require(low->text().toDouble()<3,"Slider did not repair an out-of-range typed threshold");
    high->setText("0.001");
    lowSlider->setValue(0);
    lowSlider->setValue(1000000);
    require(low->text().toDouble()<.001,"Fine typed high threshold produced an invalid low slider range");
}

void testToneSliderWheelScrollsPanelWithoutEditing()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create wheel fixture");
    file.write("[general]\nrenderer: VP Renderer\n[vprenderer.Test]\nquality: high\ntone_mapping: spline\nknee_adaptation: 0.6\n");
    file.close();
    const QByteArray original = readBytes(path);
    ConfigEditorWindow window(path, 0, true);
    window.show(); window.selectPage(2);
    for (const char* section : { "toneMapping", "toneCurves", "tonePeak" })
        requireControl<QToolButton>(window, QString("rendererSection.") + section)->setChecked(true);
    auto events = [] { for (int n = 0; n < 5; ++n) QApplication::processEvents(); };
    events();
    auto* workspace = requireControl<QWidget>(window, "workspace.config.vprenderer.profiles");
    auto* scroll = requireControl<QScrollArea>(*workspace, "workspaceSettingsViewport");
    auto* slider = requireControl<QSlider>(window, "config.vprenderer.knee_adaptation.slider");
    auto* edit = requireControl<QLineEdit>(window, "config.vprenderer.knee_adaptation");
    auto* apply = requireControl<QPushButton>(window, "applyConfiguration");
    require(slider->isEnabled(), "Wheel fixture slider is disabled");
    auto* bar = scroll->verticalScrollBar();
    require(bar->maximum() > 0, "Wheel fixture has no vertical scroll range");
    for (bool focused : { false, true })
    {
        if (focused) slider->setFocus(); else slider->clearFocus();
        scroll->ensureWidgetVisible(slider); events();
        const int beforeScroll = bar->value();
        const int beforeValue = slider->value();
        const QString beforeText = edit->text();
        const bool beforeApply = apply->isEnabled();
        const QPointF local = slider->rect().center();
        QWheelEvent wheel(local, slider->mapToGlobal(local.toPoint()), QPoint(),
            QPoint(0, beforeScroll < bar->maximum() ? -120 : 120),
            Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(slider, &wheel); events();
        require(slider->value() == beforeValue && edit->text() == beforeText,
            "Mouse wheel changed a tone-mapping value");
        require(apply->isEnabled() == beforeApply, "Wheel changed pending-edit state");
        require(bar->value() != beforeScroll, "Wheel over slider did not scroll the panel");
    }
    slider->setFocus();
    const int beforeKey = slider->value();
    QKeyEvent key(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
    QApplication::sendEvent(slider, &key);
    require(slider->value() > beforeKey, "Wheel suppression disabled keyboard adjustment");
    require(readBytes(path) == original, "Scrolling or keyboard adjustment wrote the configuration");
}
void testWheelGuardsAllConfigValueControlsAndAllowsPopupLists()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    const QByteArray original = readBytes(path);
    ConfigEditorWindow window(path, 0, true);
    window.show();
    auto events = [] { for (int n = 0; n < 5; ++n) QApplication::processEvents(); };
    events();
    auto wheelOver = [&](QWidget* target, int delta) {
        const QPointF local = target->rect().center();
        QWheelEvent wheel(local, target->mapToGlobal(local.toPoint()), QPoint(),
            QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(target, &wheel);
    };
    int comboCount = 0, spinCount = 0;
    for (auto* combo : window.findChildren<QComboBox*>())
    {
        if (!combo->isEnabled() || combo->count() < 2) continue;
        const int before = combo->currentIndex();
        for (bool focus : { false, true })
        {
            if (focus) combo->setFocus(); else combo->clearFocus();
            wheelOver(combo->isEditable() ? static_cast<QWidget*>(combo->lineEdit()) : combo,
                before < combo->count() - 1 ? -120 : 120);
            require(combo->currentIndex() == before,
                QString("Wheel changed dropdown %1").arg(combo->objectName()).toStdString().c_str());
        }
        ++comboCount;
    }
    for (auto* spin : window.findChildren<QSpinBox*>())
    {
        if (!spin->isEnabled() || spin->minimum() == spin->maximum()) continue;
        const int before = spin->value();
        for (bool focus : { false, true })
        {
            if (focus) spin->setFocus(); else spin->clearFocus();
            wheelOver(spin->findChild<QLineEdit*>(), before < spin->maximum() ? 120 : -120);
            require(spin->value() == before, "Wheel changed a numeric field through its editor");
        }
        ++spinCount;
    }
    require(comboCount > 0 && spinCount > 0, "No real Config value controls were checked");
    std::cout << "WHEEL: " << comboCount << " dropdowns and " << spinCount << " numeric controls protected" << std::endl;

    // Controls created after the main window, including floating dialogs, must
    // follow the same policy without per-widget installation.
    QDialog dialog(&window);
    auto* layout = new QVBoxLayout(&dialog);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true); layout->addWidget(scroll);
    auto* content = new QWidget;
    auto* form = new QVBoxLayout(content);
    auto* combo = new QComboBox;
    for (int n = 0; n < 60; ++n) combo->addItem(QString::number(n));
    combo->setMaxVisibleItems(8); form->addWidget(combo);
    auto* spin = new QDoubleSpinBox;
    spin->setValue(10); form->addWidget(spin); form->addSpacing(900);
    scroll->setWidget(content);
    dialog.resize(420, 220); dialog.show(); events();
    for (QWidget* target : {static_cast<QWidget*>(combo), static_cast<QWidget*>(spin->findChild<QLineEdit*>())})
    {
        scroll->ensureWidgetVisible(target); events();
        auto* bar = scroll->verticalScrollBar(); bar->setValue(0);
        target->setFocus(); wheelOver(target, -120); events();
        require(combo->currentIndex() == 0 && spin->value() == 10,
            "Wheel changed a dynamically created dialog value");
        require(bar->value() > 0, "Wheel over a dialog value control did not scroll its page");
    }
    scroll->ensureWidgetVisible(combo); events();
    combo->showPopup(); events();
    auto* popupBar = combo->view()->verticalScrollBar();
    require(popupBar->maximum() > 0, "Popup fixture has no scroll range");
    const int beforePopup = popupBar->value();
    wheelOver(combo->view()->viewport(), -120); events();
    require(popupBar->value() > beforePopup, "Open dropdown list no longer scrolls");
    combo->hidePopup();
    const int beforeKey = combo->currentIndex();
    QKeyEvent key(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QApplication::sendEvent(combo, &key);
    require(combo->currentIndex() != beforeKey, "Wheel policy disabled deliberate keyboard selection");
    require(readBytes(path) == original, "Wheel protection test wrote the source configuration");
}
void testToneMappingControls()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create tone fixture");
    file.write("[vprenderer.First]\nquality: high\nknee_adaptation: 0.6\n[vprenderer.Second]\nquality: balanced\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto editor = [&](const char* key) { return requireControl<QLineEdit>(window, QString("config.vprenderer.")+key); };
    auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.profiles");
    auto* apply = requireControl<QPushButton>(window, "applyConfiguration");
    auto* slider = requireControl<QSlider>(window, "config.vprenderer.knee_adaptation.slider");
    auto* reset = requireControl<QToolButton>(window, "config.vprenderer.knee_adaptation.reset");
    require(editor("knee_adaptation")->text() == "0.6", "Saved tuning not loaded");
    require(editor("percentile")->text() == "99.995", "HQ percentile default incorrect");
    slider->setValue(750000);
    require(editor("knee_adaptation")->text() == "0.75", "Slider did not update numeric field");
    editor("knee_adaptation")->setText("0.125");
    require(slider->value() == 125000, "Numeric field did not update slider");
    profiles->setCurrentRow(1);
    require(editor("knee_adaptation")->text() == "0.6", "Named tone profile did not retain its frozen saved baseline");
    require(editor("percentile")->text() == "100", "Balanced percentile default incorrect");
    reset->click();
    require(editor("knee_adaptation")->text() == "0.4" && reset->toolTip().contains("0.4"), "Reset did not show built-in value");
    save(window);
    const auto saved = readBytes(path);
    require(saved.contains("knee_adaptation: AUTO"), "Reset did not explicitly override inherited value");
    require(!saved.contains("percentile:"), "Merely viewing defaults changed configuration");
    editor("smoothing_period")->setText("1001");
    require(!apply->isEnabled() && editor("smoothing_period")->text() == "1001", "Invalid typed value was not retained and rejected");
    editor("smoothing_period")->setText("1000");
    editor("scene_threshold_low")->setText("5");
    require(!apply->isEnabled(), "Invalid inherited scene threshold pair accepted");
    editor("scene_threshold_high")->setText("6");
    require(apply->isEnabled(), "Valid scene threshold pair rejected");
    editor("knee_minimum")->setText("0.45");
    require(editor("knee_default")->text() == "0.45", "Automatic fallback knee did not follow bounds");
    editor("knee_default")->setText("0.4");
    require(!apply->isEnabled(), "Explicit fallback below knee minimum accepted");
    requireControl<QToolButton>(window,"config.vprenderer.knee_default.reset")->click();
    require(apply->isEnabled(), "Fallback reset did not clear validation");
    require(editor("knee_default")->text().toDouble() > editor("knee_minimum")->text().toDouble() &&
        editor("knee_default")->text().toDouble() < editor("knee_maximum")->text().toDouble(),
        "Fallback reset selected a forbidden boundary");
    auto* curve = requireControl<QComboBox>(window,"config.vprenderer.tone_mapping");
    curve->setCurrentIndex(curve->findData("bt2390"));
    require(!editor("slope_tuning")->isEnabled() && editor("knee_offset")->isEnabled(), "Curve applicability incorrect");
    auto* peak = requireControl<QComboBox>(window,"config.vprenderer.peak_detection");
    peak->setCurrentIndex(peak->findData("off"));
    require(!editor("percentile")->isEnabled(), "Peak Off did not disable tuning controls");
    save(window);
    ConfigEditorWindow reloaded(path, 0, true);
    requireControl<QListWidget>(reloaded,"config.vprenderer.profiles")->setCurrentRow(1);
    require(requireControl<QLineEdit>(reloaded,"config.vprenderer.knee_adaptation")->text()=="0.4", "Reset did not survive reload");
    require(requireControl<QLineEdit>(reloaded,"config.vprenderer.scene_threshold_high")->text()=="6", "Peak settings did not survive reload");
    // The new section reset affects visible controls; hidden peak settings stay saved.
    requireControl<QPushButton>(window,"config.vprenderer.tonePeak.restore_defaults")->click();
    require(editor("smoothing_period")->text()=="1000", "Hidden peak settings changed on visible-only reset");
    peak->setCurrentIndex(peak->findData("high_quality"));
    requireControl<QPushButton>(window,"config.vprenderer.tonePeak.restore_defaults")->click();
    require(editor("scene_threshold_low")->text()=="1" && editor("scene_threshold_high")->text()=="3" &&
        editor("smoothing_period")->text()=="20", "Section restore did not restore all defaults");
    const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!captures.isEmpty()) {
        profiles->setCurrentRow(0);
        window.selectPage(2);
        window.resize(1120, 1120);
        window.show();
        for (const char* id : { "toneCurves", "tonePeak" }) {
            auto* toggle = requireControl<QToolButton>(window, QString("rendererSection.")+id);
            toggle->setChecked(true);
            auto* section = requireControl<QWidget>(window, QString("rendererSection.")+id+".content")->parentWidget();
            QCoreApplication::processEvents();
            for (QWidget* parent=section->parentWidget(); parent; parent=parent->parentWidget())
                if (auto* scroll=qobject_cast<QScrollArea*>(parent)) { scroll->ensureWidgetVisible(section); break; }
            QCoreApplication::processEvents();
            require(window.grab().save(QDir(captures).filePath(QString(id)+".png")), "Cannot capture tone controls");
            toggle->setChecked(false);
        }
    }
}

void testRendererPromotionMigrationAndCacheSelection()
{
    for (const auto* original : { "VP Renderer (Beta)", "vp renderer (beta)", "VP Renderer",
        "VP Renderer (Legacy)", "DirectShow - madVR", "" })
    {
        QTemporaryDir directory;
        const QString path = directory.filePath("VideoProcessor.cfg");
        const QByteArray rendererName(original);
        const QByteArray initial = "# keep this comment\n[general]\n" +
            (rendererName.isEmpty() ? QByteArray() : "renderer: " + rendererName + " # renderer comment\n") +
            "noui: true # keep this setting\n[vprenderer.Default]\nquality: high\n";
        QFile file(path);
        require(file.open(QIODevice::WriteOnly) && file.write(initial) == initial.size(),
            "Cannot create renderer migration fixture");
        file.close();
        const QString expected = rendererName == "DirectShow - madVR" ?
            QString::fromLatin1(original) : QStringLiteral("VP Renderer");
        ConfigEditorWindow window(path, 0, true);
        const QStringList choices{ "VP Renderer", "DirectShow - madVR" };
        window.setRendererDiscoveryForTesting(choices, choices);
        auto* renderer = requireControl<QComboBox>(window, "config.general.renderer");
        require(renderer->currentData().toString() == expected,
            "Existing or omitted renderer did not select the expected upgraded renderer");
        require(renderer->findData("VP Renderer (Legacy)") < 0, "Legacy renderer is still offered");
        require(renderer->findData("VP Renderer (Beta)") < 0,
            "Beta name is still offered as a selectable renderer");
        require(readBytes(path) == initial, "Opening Config rewrote the existing file before save");
        save(window);
        const auto saved = readBytes(path);
        require(saved.contains("renderer: " + expected.toLatin1()), "Renderer choice was not saved canonically");
        require(saved.contains("# keep this comment") && saved.contains("noui: true # keep this setting"),
            "Renderer migration changed unrelated configuration content");
        if (!rendererName.isEmpty())
            require(saved.contains("# renderer comment"), "Renderer migration removed the inline comment");
        ConfigEditorWindow reopened(path, 0, true);
        reopened.setRendererDiscoveryForTesting(choices, choices);
        require(requireControl<QComboBox>(reopened, "config.general.renderer")->currentData().toString() == expected,
            "Renderer selection did not survive save and reopen");
        if (expected == "DirectShow - madVR") continue;
        const bool promoted = expected == "VP Renderer";
        require(requireControl<QCheckBox>(reopened, "config.vprenderer.dynamic_target")->isEnabled() == promoted,
            "Promoted renderer controls followed the wrong renderer");
        const QDir selectedCache(directory.filePath(promoted ? "vprenderer-beta" : "vprenderer"));
        const QDir otherCache(directory.filePath(promoted ? "vprenderer" : "vprenderer-beta"));
        for (const auto& cache : { selectedCache, otherCache })
        {
            require(QDir().mkpath(cache.path()), "Cannot create renderer cache fixture directory");
            QFile cached(cache.filePath("VideoProcessorShaderCache.bin"));
            require(cached.open(QIODevice::WriteOnly) && cached.write("cached") == 6, "Cannot create cache fixture");
        }
        requireControl<QPushButton>(reopened, "config.shader.cache.clear")->click();
        require(!QFileInfo::exists(selectedCache.filePath("VideoProcessorShaderCache.bin")) &&
            QFileInfo::exists(selectedCache.filePath("VideoProcessorShaderCache.clear")),
            "Cache clear did not target the selected renderer");
        require(QFileInfo::exists(otherCache.filePath("VideoProcessorShaderCache.bin")) &&
            !QFileInfo::exists(otherCache.filePath("VideoProcessorShaderCache.clear")),
            "Cache clear touched the other renderer cache");
    }
}

void testBetaToneMappingControls()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create Beta fixture");
    file.write("[general]\nrenderer: DirectShow - madVR\n[vprenderer.First]\nquality: high\n[vprenderer.Second]\nquality: balanced\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    window.setRendererDiscoveryForTesting({"VP Renderer", "DirectShow - madVR"}, {"VP Renderer", "DirectShow - madVR"});
    auto* renderer = requireControl<QComboBox>(window, "config.general.renderer");
    auto* dynamic = requireControl<QCheckBox>(window, "config.vprenderer.dynamic_target");
    auto* custom = requireControl<QCheckBox>(window, "config.vprenderer.custom_tone_mapping");
    require(!custom->isChecked() && !custom->isEnabled(), "Gamut overflow correction must default Off and be disabled in release");
    require(custom->accessibleName() == "Gamut overflow correction (Experimental)", "Correction label must identify experimental status");
    require(custom->toolTip().contains("near or beyond") && custom->toolTip().contains("after the selected gamut mapping") && custom->toolTip().contains("May reduce brightness or saturation") && custom->toolTip().contains("Off: original"), "Correction tooltip must explain placement, tradeoff and original path");
    auto* gamut = requireControl<QComboBox>(window, "config.vprenderer.gamut_mapping");
    auto* film = requireControl<QLineEdit>(window, "config.vprenderer.film_strength");
    auto* clip = requireControl<QLineEdit>(window, "config.vprenderer.mastering_clip");
    require(dynamic->isChecked() && film->text() == "0.3" && clip->text() == "1", "Beta defaults incorrect");
    require(!dynamic->isEnabled() && !film->isEnabled() && !clip->isEnabled(), "Stable must disable Beta controls");
    renderer->setCurrentIndex(renderer->findData("VP Renderer"));
    require(custom->isEnabled() && dynamic->isEnabled() && film->isEnabled() && clip->isEnabled(), "Beta controls did not enable");
    custom->setChecked(true);
    require(gamut->isEnabled(), "Upstream gamut choice must remain available with residual correction");
    gamut->setCurrentIndex(gamut->findData("relative"));
    dynamic->setChecked(false); film->setText("0.75"); clip->setText("0.5");
    requireControl<QListWidget>(window, "config.vprenderer.profiles")->setCurrentRow(1);
    require(custom->isChecked() && !dynamic->isChecked() && film->text() == "0.75" && gamut->property("effectiveValue").toString() == "relative", "Beta settings and selected gamut did not inherit");
    renderer->setCurrentIndex(renderer->findData("DirectShow - madVR"));
    require(!custom->isEnabled() && custom->isChecked() && !film->isEnabled() && film->text() == "0.75", "Stable selection changed saved Beta values");
    require(requireControl<QComboBox>(window, "config.vprenderer.gamut_mapping")->isEnabled(), "Stable shared gamut control must remain available");
    save(window);
    const auto saved = readBytes(path);
    require(saved.contains("gamut_mapping: relative"), "Upstream gamut selection was not saved with correction enabled");
    require(saved.contains("custom_tone_mapping: true") && saved.contains("dynamic_target: false") && saved.contains("film_strength: 0.75") && saved.contains("mastering_clip: 0.5"), "Beta fields were not saved");
    ConfigEditorWindow enabledReload(path, 0, true);
    enabledReload.setRendererDiscoveryForTesting({"VP Renderer", "DirectShow - madVR"}, {"VP Renderer", "DirectShow - madVR"});
    requireControl<QListWidget>(enabledReload, "config.vprenderer.profiles")->setCurrentRow(1);
    require(requireControl<QCheckBox>(enabledReload, "config.vprenderer.custom_tone_mapping")->isChecked(), "Existing persisted custom_tone_mapping key must reload correction On");
    requireControl<QComboBox>(enabledReload, "config.general.renderer")->setCurrentIndex(
        requireControl<QComboBox>(enabledReload, "config.general.renderer")->findData("VP Renderer"));
    require(requireControl<QComboBox>(enabledReload, "config.vprenderer.gamut_mapping")->isEnabled(), "Reloaded correction must preserve upstream gamut editing");
    renderer->setCurrentIndex(renderer->findData("VP Renderer"));
    custom->setChecked(false); dynamic->setChecked(true);
    requireControl<QToolButton>(window,"config.vprenderer.film_strength.reset")->click();
    requireControl<QToolButton>(window,"config.vprenderer.mastering_clip.reset")->click();
    require(!custom->isChecked() && dynamic->isChecked() && film->text() == "0.3" && clip->text() == "1", "Beta restore failed");
    require(gamut->isEnabled() && gamut->property("effectiveValue").toString() == "relative", "Correction reset must retain upstream gamut choice");
    film->setText("2.1");
    require(!requireControl<QPushButton>(window, "applyConfiguration")->isEnabled(), "Invalid Beta field accepted");
    film->setText("0.3"); save(window);
    ConfigEditorWindow reloaded(path, 0, true);
    requireControl<QListWidget>(reloaded, "config.vprenderer.profiles")->setCurrentRow(1);
    require(requireControl<QCheckBox>(reloaded, "config.vprenderer.dynamic_target")->isChecked(), "Dynamic target reset did not survive reload");
    require(!requireControl<QCheckBox>(reloaded, "config.vprenderer.custom_tone_mapping")->isChecked(), "Original mapping reset did not survive reload");
    const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!captures.isEmpty()) {
        window.selectPage(2); window.resize(1440, 1100); window.show();
        requireControl<QToolButton>(window, "rendererSection.toneMapping")->setChecked(true);
        QCoreApplication::processEvents();
        require(window.grab().save(QDir(captures).filePath("beta-highlight.png")), "Cannot capture Beta controls");
        renderer->setCurrentIndex(renderer->findData("DirectShow - madVR"));
        QCoreApplication::processEvents();
        require(window.grab().save(QDir(captures).filePath("stable-highlight.png")), "Cannot capture stable controls");
    }
}

void testHdrTargetLuminanceValidationRetainsSavedValue()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    ConfigEditorWindow window(path, 0, true);
    auto* white = requireControl<QLineEdit>(window, "config.vprenderer.sdr_target_nits");
    auto* black = requireControl<QLineEdit>(window, "config.vprenderer.sdr_black_nits");
    auto* apply = requireControl<QPushButton>(window, "applyConfiguration");
    auto* status = requireControl<QLabel>(window, "configurationStatus");
    black->setText("0");
    for (const QString& valid : { "0.000002", "0.01", "1", "39", "501", "600", "4000", "10000" })
    {
        white->setText(valid);
        require(white->hasAcceptableInput(), "Luminance widget still restricts libplacebo's range");
        save(window);
        require(readBytes(path).contains(("sdr_target_nits: " + valid).toUtf8()), "Expanded white did not persist exactly");
    }
    const auto saved = readBytes(path);
    for (const QString& invalid : { "10000.1", "0", "-1", "0.000001", "1e-12", "nan", "inf" })
    {
        white->setText(invalid);
        QCoreApplication::processEvents();
        require(!apply->isEnabled() && status->text().contains("10000"), "Invalid white not visibly rejected");
        require(white->text() == invalid && readBytes(path) == saved, "Invalid white changed the saved config");
    }
    white->setText("10000");
    for (const QString& invalid : { "-1", "10000", "10001", "nan", "inf" })
    {
        black->setText(invalid);
        QCoreApplication::processEvents();
        require(!apply->isEnabled() && status->text().contains("sdr_black_nits"), "Invalid black not rejected");
    }
    black->setText("600");
    require(black->hasAcceptableInput(), "Black still has a 500-nit cap");
    save(window);
    ConfigEditorWindow reloaded(path, 0, true);
    require(requireControl<QLineEdit>(reloaded, "config.vprenderer.sdr_target_nits")->text() == "10000" &&
        requireControl<QLineEdit>(reloaded, "config.vprenderer.sdr_black_nits")->text() == "600", "Expanded luminance failed reload");
}

void testBlackDefaultAndLegacyAutoInheritance()
{
    for (const QByteArray blackLine : { QByteArray(), QByteArray("sdr_black_nits: AUTO\n"),
        QByteArray("sdr_black_nits: 0.025\n") })
    {
        QTemporaryDir directory;
        const QString path = directory.filePath("VideoProcessor.cfg");
        QFile file(path);
        require(file.open(QIODevice::WriteOnly), "Cannot create black default fixture");
        file.write("[vprenderer.First]\nsdr_target_nits: 100\n" + blackLine +
            "[vprenderer.Second]\nsdr_target_nits: 200\n");
        file.close();
        ConfigEditorWindow window(path, 0, true);
        window.setActiveProfileStatusForTesting({}, {}, {}, {}, {});
        auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.profiles");
        auto* black = requireControl<QLineEdit>(window, "config.vprenderer.sdr_black_nits");
        auto* status = requireControl<QLabel>(window, "config.vprenderer.sdr_black_nits.auto_status");
        for (int row : { 0, 1, 0 })
        {
            profiles->setCurrentRow(row);
            QCoreApplication::processEvents();
            const QString expected = blackLine.isEmpty() ? "0" :
                blackLine.contains("AUTO") ? "AUTO" : "0.025";
            require(black->text().compare(expected, Qt::CaseInsensitive) == 0,
                "Default/inherited black differs from effective value");
            if (blackLine.contains("AUTO"))
                require(status->text() == "Resolved: 0 nits (0.000001 nit internally)",
                    "Legacy Auto black still depends on inherited white");
        }
        auto* white = requireControl<QLineEdit>(window, "config.vprenderer.sdr_target_nits");
        white->setText("150");
        save(window);
        ConfigEditorWindow reloaded(path, 0, true);
        requireControl<QListWidget>(reloaded, "config.vprenderer.profiles")->setCurrentRow(1);
        require(requireControl<QLineEdit>(reloaded, "config.vprenderer.sdr_black_nits")->text()
            .compare(black->text(), Qt::CaseInsensitive) == 0,
            "Black default/inherited value changed on save and reload");
    }
}

void testInheritedHdrTargetLuminanceValidation()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create inherited luminance fixture");
    file.write("[vprenderer.First]\nsdr_target_nits: 1000\nsdr_black_nits: 300\n"
        "[vprenderer.Second]\nsdr_target_nits: 2000\n"
        "[vprenderer.Third]\ntone_mapping: spline\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.profiles");
    profiles->setCurrentRow(1);
    auto* white = requireControl<QLineEdit>(window, "config.vprenderer.sdr_target_nits");
    auto* black = requireControl<QLineEdit>(window, "config.vprenderer.sdr_black_nits");
    auto* apply = requireControl<QPushButton>(window, "applyConfiguration");
    white->setText("200");
    require(!apply->isEnabled(), "Previously inherited black above explicit white escaped validation");
    white->clear();
    black->setText("500");
    require(!apply->isEnabled(), "Cleared white validated against another profile instead of the built-in default");
    white->setText("1000");
    black->clear();
    require(apply->isEnabled(), "Restoring the inherited black should allow a white of 1000");
    profiles->setCurrentRow(2);
    require(white->text() == "1000" && black->text() == "300",
        "Opening the inherited profile did not materialize its luminance");
    white->setText("200");
    black->clear();
    require(!apply->isEnabled(), "Clearing inherited black must still validate the saved fallback");
    white->clear();
    black->setText("500");
    require(apply->isEnabled(), "Clearing inherited white must validate against its saved fallback");
    save(window);
    ConfigEditorWindow reopened(path, 0, true);
    auto* reopenedProfiles = requireControl<QListWidget>(reopened, "config.vprenderer.profiles");
    auto* reopenedWhite = requireControl<QLineEdit>(reopened, "config.vprenderer.sdr_target_nits");
    auto* reopenedBlack = requireControl<QLineEdit>(reopened, "config.vprenderer.sdr_black_nits");
    reopenedProfiles->setCurrentRow(1);
    require(reopenedWhite->text() == "1000" && reopenedBlack->text() == "300",
        "Save did not restore the previously inherited black");
    reopenedProfiles->setCurrentRow(2);
    require(reopenedWhite->text() == "1000" && reopenedBlack->text() == "500",
        "Save did not restore the previously inherited white");
}

void testAuditedBooleanAliasesAndInheritedAutoStatus()
{
    for (const QByteArray alias : { "true", "yes", "on", "1", "false", "no", "off", "0" })
    {
        QTemporaryDir dir; const QString path = dir.filePath("VideoProcessor.cfg");
        QFile file(path); require(file.open(QIODevice::WriteOnly), "fixture");
        file.write("[vprenderer.First]\nquality: fast\n[vprenderer.Child]\ntone_mapping: reinhard\n"
            "[vprenderer.color.First]\noutput_range: limited\noutput_transport_gamma: auto\noutput_diagnostics: " + alias +
            "\nreport_bt2020_to_display: " + alias + "\n[vprenderer.color.Child]\noutput_gamma: 2.2\n"
            "[vprenderer.zoom.First]\nsubtitle_fit: " + alias + "\n"); file.close();
        ConfigEditorWindow window(path, 0, true);
        window.setActiveProfileStatusForTesting({}, {}, {}, {}, {});
        requireControl<QListWidget>(window,"config.vprenderer.profiles")->setCurrentRow(1);
        requireControl<QListWidget>(window,"config.vprenderer.color.profiles")->setCurrentRow(1);
        const bool expected = alias == "true" || alias == "yes" || alias == "on" || alias == "1";
        for (const char* key : { "output_diagnostics", "report_bt2020_to_display" })
            require(requireControl<QCheckBox>(window,"config.vprenderer.color."+QString::fromLatin1(key))->isChecked() == expected,"Boolean alias differs from runtime");
        require(requireControl<QComboBox>(window,"config.vprenderer.peak_detection")->currentData() == "off", "Inherited Fast shown as High");
        require(requireControl<QLabel>(window,"config.vprenderer.color.output_transport_gamma.auto_status")->text() == "Resolved: 2.4", "Inherited Limited shown unused");
        save(window);
        require(readBytes(path).contains("output_diagnostics: " + alias), "Untouched Boolean alias rewritten");
    }
}

void testInvalidAuditedValuesRemainActionable()
{
    for (const QByteArray extra : {
        QByteArray("[vprenderer.scaling.First]\ndownscaler: typo_filter\n"),
        QByteArray("[vprenderer.zoom.First]\nfixed_crop_aspect: typo_aspect\n"),
        QByteArray("[vprenderer]\nquality: high\n[vprenderer.Base]\nquality: fast\n") })
    {
        QTemporaryDir dir; const QString path=dir.filePath("VideoProcessor.cfg");
        QFile file(path); require(file.open(QIODevice::WriteOnly),"fixture");
        file.write(extra); file.close();
        ConfigEditorWindow window(path,0,true);
        requireControl<QLineEdit>(window,"config.vprenderer.sdr_target_nits")->setText("210");
        require(readBytes(path)==extra,"Opening invalid input changed the file");
        requireControl<QPushButton>(window,"applyConfiguration")->click();
        require(readBytes(path)==extra,(QByteArray("Apply silently saved invalid input: ")+extra+" saved: "+readBytes(path)).constData());
        const QString status = requireControl<QLabel>(window,"configurationStatus")->text();
        require(status.contains(extra.contains("typo_filter") ? "downscaler" :
            extra.contains("typo_aspect") ? "fixed_crop_aspect" : "conflicts"),
            ("Validation error was not actionable: " + status).toStdString().c_str());
        if (extra.contains("typo_filter"))
            require(requireControl<QComboBox>(window,"config.vprenderer.scaling.downscaler")->currentData()=="typo_filter","Unknown downscaler was erased");
        if (extra.contains("typo_aspect"))
            require(requireControl<QLineEdit>(window,"config.vprenderer.zoom.fixed_crop_aspect")->text()=="typo_aspect","Invalid fixed crop erased");
    }
}

void testDiagnosticPresetDescribesFlagsAndRetentionUsesDefault()
{
    QTemporaryDir dir; const QString path=dir.filePath("VideoProcessor.cfg");
    QFile file(path); require(file.open(QIODevice::WriteOnly),"fixture");
    file.write("[vprenderer.First]\nquality: high\n[vprenderer.color.First]\noutput_path_profile: proposed\n"
        "[vprenderer.color.Child]\noutput_diagnostics: yes\n[logging]\ndebug_log_retention: 500\n"); file.close();
    ConfigEditorWindow window(path,0,true);
    auto* preset=requireControl<QComboBox>(window,"config.vprenderer.color.output_path_profile");
    require(preset->currentData()=="legacy","Handwritten preset falsely reports enabled diagnostics");
    require(!requireControl<QCheckBox>(window,"config.vprenderer.color.output_diagnostics")->isChecked(),"Loading preset enabled diagnostics");
    requireControl<QListWidget>(window,"config.vprenderer.color.profiles")->setCurrentRow(1);
    require(preset->currentData()=="proposed","Preset ignores effective diagnostic flags");
    auto* retention = requireControl<QSpinBox>(window, "config.logging.debug_log_retention");
    require(retention->value() == 10, "Invalid retention does not show runtime default");
    auto* enhanced = requireControl<QCheckBox>(window, "config.logging.debug");
    auto* counter = requireControl<QCheckBox>(window, "config.logging.always_show_frame_counter");
    require(!counter->isEnabled(), "Counter should require enhanced logging");
    enhanced->setChecked(true);
    require(counter->isEnabled(), "Enhanced logging should enable the counter preference");
    counter->setChecked(true);
    enhanced->setChecked(false);
    require(!counter->isEnabled() && counter->isChecked(), "Disabling enhanced logging should retain the preference");
    enhanced->setChecked(true);
    require(counter->isEnabled() && counter->isChecked(), "Re-enabling enhanced logging should restore the preference");
    require(retention->isEnabled(), "Enhanced logging disabled retention");
    requireControl<QCheckBox>(window, "config.logging.enabled")->setChecked(false);
    require(!retention->isEnabled(), "Disabled logging left retention editable");
    require(!counter->isEnabled(), "Disabled master logging left the counter editable");
    requireControl<QCheckBox>(window,"config.vprenderer.color.diagnostic_disable_compute")->setChecked(true);
    require(preset->currentData()=="custom","Edited flag did not derive Custom");
    requireControl<QCheckBox>(window,"config.vprenderer.color.diagnostic_disable_compute")->setChecked(false);
    require(preset->currentData()=="proposed","Returning to preset flags did not derive preset");
}

void testOmittedAndAutoFrameOffsetDisplayNinety()
{
    for (const QByteArray line : { QByteArray(), QByteArray("frame_offset: AUTO\n"), QByteArray("frame_offset: 0\n") })
    {
        QTemporaryDir dir; const QString path=dir.filePath("VideoProcessor.cfg");
        QFile file(path); require(file.open(QIODevice::WriteOnly),"fixture");
        file.write("[directshow]\n"+line+"[vprenderer.First]\nquality: high\n"
            "[vprenderer.viewport.First]\nautomatic_crop: false\n"); file.close();
        ConfigEditorWindow window(path,0,true);
        auto* aspect = requireControl<QLineEdit>(window,"config.vprenderer.viewport.screen_aspect");
        require(aspect->text().isEmpty() && aspect->placeholderText().contains("output display"),
            "Omitted screen aspect fabricates a 16:9 setting");
        const bool automatic=!line.contains(": 0");
        require(requireControl<QCheckBox>(window,"config.directshow.frame_offset.auto")->isChecked()==automatic,"Wrong timing mode");
        require(requireControl<QSpinBox>(window,"config.directshow.frame_offset.value")->value()==(automatic?90:0),"Wrong timing default");
    }
}

void testEveryPageRoundTrips()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    {
        QFile file(path);
        require(file.open(QIODevice::Append),
            "Cannot add the GLSL-only shader fixture");
        const QByteArray glslOnlyMember =
            "\n[shader.nls.plus]\n"
            "shader_type: nls\n"
            "label: NLS+\n"
            "stage: pre_resize\n"
            "glsl_file: NLSPlus.glsl\n"
            "\n[shader.standard]\n"
            "type: multi\n"
            "\n[shader.standard.debanding_mild]\n"
            "shader_type: custom\n"
            "label: Debanding Mild\n"
            "stage: pre_resize\n"
            "hlsl_file: Debanding mild.hlsl\n"
            "threshold: 32\n";
        require(file.write(glslOnlyMember) == glslOnlyMember.size(),
            "Cannot write the GLSL-only shader fixture");
    }
    ConfigEditorWindow window(path, 0, true);

    QStackedWidget* pages = requireControl<QStackedWidget>(window,
        QStringLiteral("settingsPages"));
    require(pages->count() == 25,
        "FilmFI and all existing settings pages must be present");
    requireControl<QTabWidget>(window, "config.state.tabs");
    for (QPushButton* button : window.findChildren<QPushButton*>())
        require(!button->property("navChild").toBool(),
            "Grouped settings still expose child entries in the left navigation");
    window.selectPage(6);
    QWidget* navigation = requireControl<QWidget>(window, QStringLiteral("sidebar"));
    require(navigation->minimumWidth() >= 172,
        "The settings navigation is too narrow for renderer child labels");
    const QString theme = VpTheme::StyleSheet();
    require(theme.contains(QStringLiteral("QPushButton[nav=\"true\"]:focus")) &&
        theme.contains(QStringLiteral("outline: 0")),
        "Focused settings navigation still uses the generic button focus box");
    require(theme.contains(QStringLiteral("QTabBar::tab:selected")) &&
        theme.contains(QStringLiteral("color: #f2f8fd")),
        "Shader section tabs do not have a visible selected state");
    require(theme.contains(QStringLiteral("min-height: 30px")) &&
        theme.contains(QStringLiteral("padding: 3px 12px")),
        "Settings navigation no longer reserves safe vertical label space");
    require(theme.contains(QStringLiteral("QDialog")) &&
        theme.contains(QStringLiteral("QDialog { background: #0b121b; }")),
        "Qt dialogs do not use the Config window background");
    window.show();
    QCoreApplication::processEvents();
    QPushButton* selectedNavigation = nullptr;
    for (QPushButton* button : window.findChildren<QPushButton*>())
    {
        if (!button->property("nav").toBool()) continue;
        require(button->height() >= button->fontMetrics().height() + 6,
            "A settings navigation label can be clipped vertically");
        if (button->isChecked()) selectedNavigation = button;
    }
    require(selectedNavigation != nullptr,
        "Settings navigation has no selected item");
    QImage navigationImage(selectedNavigation->size(), QImage::Format_ARGB32);
    navigationImage.fill(Qt::transparent);
    selectedNavigation->render(&navigationImage);
    require(navigationImage.pixelColor(selectedNavigation->width() - 8,
        selectedNavigation->height() / 2) == QColor(QStringLiteral("#13283a")),
        "Settings navigation stylesheet did not render its selected background");

    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.general.capture_device")),
        QStringLiteral("Decklink Test Device"));
    QComboBox* captureInput = requireControl<QComboBox>(window,
        QStringLiteral("config.general.capture_input"));
    selectData(captureInput, QStringLiteral("HDMI"));
    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.general.renderer")),
        QStringLiteral("VideoProcessor Renderer (Alpha)"));
    requireControl<QCheckBox>(window, QStringLiteral("config.general.fullscreen"))->setChecked(false);
    requireControl<QCheckBox>(window, QStringLiteral("config.general.startminimized"))->setChecked(false);
    requireControl<QCheckBox>(window, QStringLiteral("config.general.scene_detect"))->setChecked(false);
    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.output_display.monitor")),
        QStringLiteral("Test Display"));
    selectData(requireControl<QComboBox>(window, QStringLiteral("config.general.video_conversion")),
        QStringLiteral("V210_TO_P010"));
    selectData(requireControl<QComboBox>(window, QStringLiteral("config.general.container_colorspace")),
        QStringLiteral("BT2020"));
	QSpinBox* profileChangeDisplay = requireControl<QSpinBox>(window,
		QStringLiteral("config.general.profile_change_display_seconds"));
	require(profileChangeDisplay->value() == 5,
		"Profile change display did not default to five seconds");
	profileChangeDisplay->setValue(0);
	require(profileChangeDisplay->specialValueText() == QStringLiteral("Off"),
		"Zero profile change display duration is not labelled Off");

    requireControl<QSpinBox>(window, QStringLiteral("config.queue.queue_size"))->setValue(48);
    requireControl<QSpinBox>(window, QStringLiteral("config.queue.presentation_queue_depth"))->setValue(6);
    requireControl<QLineEdit>(window, QStringLiteral("config.queue.shortcut"))
        ->setText(QStringLiteral("Ctrl+q"));

    requireControl<QLineEdit>(window, QStringLiteral("config.vprenderer.sdr_target_nits"))
        ->setText(QStringLiteral("220"));
    selectData(requireControl<QComboBox>(window, QStringLiteral("config.vprenderer.tone_mapping")),
        QStringLiteral("spline"));
    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.input_processing.video_conversion")),
        QStringLiteral("V210_TO_P010"));
    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.input_processing.hdr_colorspace")),
        QStringLiteral("FOLLOW_INPUT_LLDV"));

    requireControl<QLineEdit>(window,
        QStringLiteral("config.vprenderer.viewport.screen_aspect"))->setText(QStringLiteral("21:10"));
    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.viewport.vertical_alignment")),
        QStringLiteral("bottom"));
    requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.zoom.automatic_crop"))->setCheckState(Qt::Checked);
    requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.zoom.crop_narrower_content_to_fill_screen"))->setCheckState(Qt::Checked);
    requireControl<QLineEdit>(window,
        QStringLiteral("config.vprenderer.zoom.crop_narrower_content_aspect_limit"))
        ->setText(QStringLiteral("2.20:1"));
    requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.zoom.crop_wider_content_to_fill_screen"))->setCheckState(Qt::Checked);
    requireControl<QLineEdit>(window,
        QStringLiteral("config.vprenderer.zoom.crop_wider_content_aspect_limit"))
        ->setText(QStringLiteral("2.76:1"));
    requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.viewport.anamorphic_enabled"))->setChecked(true);
    requireControl<QLineEdit>(window,
        QStringLiteral("config.vprenderer.viewport.anamorphic_scale"))->setText(QStringLiteral("4:3"));

    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.directshow.renderer_start_stop_time_method")),
        QStringLiteral("RATIONAL_RATIONAL"));
    requireControl<QCheckBox>(window,
        QStringLiteral("config.directshow.frame_offset.auto"))->setChecked(false);
    requireControl<QSpinBox>(window,
        QStringLiteral("config.directshow.frame_offset.value"))->setValue(75);
    QSpinBox* frameOffsetValue = requireControl<QSpinBox>(window,
        QStringLiteral("config.directshow.frame_offset.value"));
    QCheckBox* frameOffsetAuto = requireControl<QCheckBox>(window,
        QStringLiteral("config.directshow.frame_offset.auto"));
    require(frameOffsetValue->parentWidget() == frameOffsetAuto->parentWidget() &&
        frameOffsetValue->parentWidget()->layout()->indexOf(frameOffsetValue) <
        frameOffsetValue->parentWidget()->layout()->indexOf(frameOffsetAuto),
        "Frame offset Auto is not positioned after the numeric entry");
    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.directshow.renderer_primaries")), QStringLiteral("BT2020"));
    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.directshow.video_conversion")), QStringLiteral("NONE"));
    selectData(requireControl<QComboBox>(window,
        QStringLiteral("config.directshow.container_colorspace")), QStringLiteral("REC709"));

    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.max_cll"))
        ->setText(QStringLiteral("1200"));
    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.max_fall"))
        ->setText(QStringLiteral("450"));

    requireControl<QLineEdit>(window, QStringLiteral("config.shortcuts.fullscreen_toggle"))
        ->setText(QStringLiteral("Ctrl+f"));
    QLineEdit* configShortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.config_editor"));
    require(configShortcut->text() == QStringLiteral("Ctrl+Shift+S"),
        "Open configuration did not default to Ctrl+Shift+S");
    configShortcut->setText(QStringLiteral("Ctrl+e"));
    QLineEdit* renderedCaptureShortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.capture_rendered_output"));
    require(renderedCaptureShortcut->text() == QStringLiteral("Ctrl+Alt+S"),
        "Rendered-output capture did not default to Ctrl+Alt+S");
    renderedCaptureShortcut->setText(QStringLiteral("Ctrl+Alt+C"));
    auto* resetStats = requireControl<QLineEdit>(window, QStringLiteral("config.shortcuts.reset_stats"));
    require(resetStats->text() == QStringLiteral("F12"), "Stats reset did not default to F12");
    resetStats->setText(QStringLiteral("Ctrl+F12"));
    QLineEdit* reapplyRulesShortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.reapply_rules"));
    require(reapplyRulesShortcut->text().isEmpty(),
        "Re-apply rules unexpectedly received a built-in shortcut");
    reapplyRulesShortcut->setText(QStringLiteral("Ctrl+Alt+R"));
    QLineEdit* showProfilesShortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.show_profiles"));
    require(showProfilesShortcut->text() == QStringLiteral("Ctrl+Alt+I"),
        "Show profiles did not default to Ctrl+Alt+I");
    showProfilesShortcut->setText(QStringLiteral("Ctrl+Alt+P"));
    QLineEdit* noUiShortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.toggle_noui"));
    require(noUiShortcut->text() == QStringLiteral("Ctrl+Shift+U"),
        "Video-only UI toggle did not default to Ctrl+Shift+U");
    noUiShortcut->setText(QStringLiteral("Alt+u"));
    QCheckBox* foregroundOnly = requireControl<QCheckBox>(window,
        QStringLiteral("config.shortcuts.foreground_only"));
    require(!foregroundOnly->isChecked(),
        "Foreground-only shortcut processing did not default to disabled");
    foregroundOnly->setChecked(true);

    window.selectPage(10);
    require(requireControl<QCheckBox>(window, QStringLiteral("config.logging.enabled"))->isChecked(),
        "Logging did not default to enabled");
    require(!requireControl<QCheckBox>(window, QStringLiteral("config.logging.debug"))->isChecked(),
        "Enhanced logging did not default to disabled");
    require(requireControl<QSpinBox>(window,
        QStringLiteral("config.logging.debug_log_retention"))->value() == 10,
        "Debug log retention did not default to 10 files");
    requireControl<QSpinBox>(window,
        QStringLiteral("config.logging.debug_log_retention"))->setValue(25);
    requireControl<QCheckBox>(window, QStringLiteral("config.logging.debug"))->setChecked(true);
    require(requireControl<QSpinBox>(window,
        QStringLiteral("config.logging.debug_log_retention"))->isEnabled(),
        "Log retention became disabled when enhanced logging was enabled");
    requireControl<QCheckBox>(window, QStringLiteral("config.logging.debug"))->setChecked(false);
    requireControl<QCheckBox>(window, QStringLiteral("config.logging.enabled"))->setChecked(false);
    require(!requireControl<QSpinBox>(window,
        QStringLiteral("config.logging.debug_log_retention"))->isEnabled(),
        "Debug log retention remained editable while logging was disabled");

    QListWidget* actions = requireControl<QListWidget>(window,
        QStringLiteral("config.actions.items"));
    require(actions->count() > 0, "Actions fixture did not load");
    actions->setCurrentRow(0);
    requireControl<QLineEdit>(window, QStringLiteral("config.actions.run"))
        ->setText(QStringLiteral("C:\\Tools\\verified-action.cmd 42"));
    selectData(requireControl<QComboBox>(window, QStringLiteral("config.actions.renderer")),
        QStringLiteral("*"));

    window.selectPage(9);
    QListWidget* shaders = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.nls.modes"));
    require(shaders->count() > 1, "NLS fixture did not load");
    require(!shaders->item(0)->text().contains(QStringLiteral("(Default)")),
        "NLS still displays a hard-coded Default role beside the profile name");
    shaders->setCurrentRow(0);
    requireControl<QLineEdit>(window, QStringLiteral("config.shader.nls.label"))
        ->setText(QStringLiteral("Off"));
    require(shaders->currentItem()->text() == QStringLiteral("Off"),
        "A root NLS profile named Off was replaced by hard-coded Default text");
    require(shaders->dragDropMode() == QAbstractItemView::InternalMove,
        "NLS profiles do not support drag reordering");
    QPushButton* addNls = requireControl<QPushButton>(window,
        QStringLiteral("config.shader.nls.add"));
    QPushButton* removeNls = requireControl<QPushButton>(window,
        QStringLiteral("config.shader.nls.remove"));
    shaders->setCurrentRow(0);
    require(removeNls->isEnabled(),
        "The first NLS profile is still protected as a fixed Default row");
    const int nlsCountBeforeAdd = shaders->count();
    addNls->click();
    require(shaders->count() == nlsCountBeforeAdd + 1 && shaders->currentItem(),
        "Add NLS profile did not create and select a named profile");
    requireControl<QLineEdit>(window, QStringLiteral("config.shader.nls.label"))
        ->setText(QStringLiteral("Temporary NLS"));
    require(shaders->currentItem()->text() == QStringLiteral("Temporary NLS"),
        "NLS display-name changes did not update the shared list immediately");
    answerMessageBox(QMessageBox::Yes);
    removeNls->click();
    require(shaders->count() == nlsCountBeforeAdd,
        "Remove NLS profile did not remove the selected named profile");
    shaders->setCurrentRow(1);
    requireControl<QLineEdit>(window, QStringLiteral("config.shader.nls.label"))
        ->setText(QStringLiteral("Verified Stretch"));
    require(window.findChild<QSpinBox*>(QStringLiteral("config.shader.nls.order")) == nullptr,
        "NLS mode order remained exposed as a numeric setting");
    require(window.findChild<QCheckBox*>(QStringLiteral("config.shader.nls.show_parameters")) == nullptr,
        "Custom shader parameters remained a checkbox setting");
    QToolButton* parameterToggle = requireControl<QToolButton>(window,
        QStringLiteral("config.shader.nls.parameters_toggle"));
    require(!parameterToggle->isChecked(), "Custom shader parameters did not start collapsed");
    parameterToggle->click();
    require(parameterToggle->isChecked(), "Custom shader parameter disclosure did not expand");
    QTableWidget* parameters = requireControl<QTableWidget>(window,
        QStringLiteral("config.shader.nls.parameters"));
    require(theme.contains(QStringLiteral("QTableWidget::item:selected")) &&
        theme.contains(QStringLiteral("background: #173c59")),
        "Selected shader parameter rows can fall back to the platform light selection color");
    require(parameters->rowCount() > 0, "Shader parameter fixture did not load");
    const QModelIndex parameterIndex = parameters->model()->index(0, 1);
    parameters->edit(parameterIndex);
    QCoreApplication::processEvents();
    QLineEdit* parameterEditor = parameters->findChild<QLineEdit*>(
        QStringLiteral("config.shader.nls.parameter_value_editor"));
    require(parameterEditor != nullptr, "Shader parameter did not use the compact editor");
    const QRect valueCell = parameters->visualRect(parameterIndex);
    const QRect expectedEditor = valueCell.adjusted(1, 1, -1, -1);
    require(parameterEditor->geometry() == expectedEditor,
        "Shader parameter editor was not aligned to its value cell");
    bool changedParameter = false;
    for (int row = 0; row < parameters->rowCount(); ++row)
        if (parameters->item(row, 0) &&
            parameters->item(row, 0)->text().compare(QStringLiteral("strength"),
                Qt::CaseInsensitive) == 0)
        {
            parameters->item(row, 1)->setText(QStringLiteral("0.85"));
            changedParameter = true;
            break;
        }
    require(changedParameter, "Structured shader parameter did not load");
    const int nlsDragSource = shaders->currentRow();
    require(shaders->model()->moveRow(QModelIndex(), nlsDragSource,
        QModelIndex(), nlsDragSource + 2),
        "The shared NLS list model rejected a drag reorder");

    int nlsPlusRow = -1;
    for (int row = 0; row < shaders->count(); ++row)
        if (shaders->item(row)->text() == QStringLiteral("NLS+"))
        {
            nlsPlusRow = row;
            break;
        }
    require(nlsPlusRow >= 0, "NLS+ shader mode did not load");
    shaders->setCurrentRow(nlsPlusRow);
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.nls.hlsl_file"))->text().isEmpty(),
        "A GLSL-only shader was given an unintended DirectShow fallback file");
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.nls.glsl_file"))->text() == QStringLiteral("NLSPlus.glsl"),
        "NLS+ did not retain its VP Renderer implementation");
    shaders->setCurrentRow(0);
    answerMessageBox(QMessageBox::Yes);
    removeNls->click();
    require(shaders->count() == nlsCountBeforeAdd - 1,
        "The first NLS profile could not be removed through the shared lifecycle");

    window.selectPage(14);
    QTabBar* shaderSections = requireControl<QTabBar>(window,
        QStringLiteral("settingsSectionTabs"));
    require(shaderSections->count() == 3 &&
        shaderSections->tabText(0) == QStringLiteral("Setup") &&
        shaderSections->tabText(1) == QStringLiteral("Standard") &&
        shaderSections->tabText(2) == QStringLiteral("NLS") &&
        shaderSections->currentIndex() == 0,
        "Shaders page does not separate Setup, Standard, and NLS in the requested order");
    require(window.findChild<QPushButton*>(
        QStringLiteral("config.shader.prepare")) == nullptr,
        "Shaders Setup still exposes exhaustive preparation");
    const QString cacheDirectoryPath = directory.filePath(QStringLiteral("vprenderer-beta"));
    require(QDir().mkpath(cacheDirectoryPath),
        "Cannot create the shader-cache test directory");
    const QString cachePath = QDir(cacheDirectoryPath).filePath(
        QStringLiteral("VideoProcessorShaderCache.bin"));
    QFile cacheFile(cachePath);
    require(cacheFile.open(QIODevice::WriteOnly) && cacheFile.write("cached") == 6,
        "Cannot create the shader-cache test fixture");
    cacheFile.close();
    requireControl<QPushButton>(window,
        QStringLiteral("config.shader.cache.clear"))->click();
    require(!QFileInfo::exists(cachePath),
        "Clear shader cache did not remove the persistent cache file");
    require(QFileInfo::exists(QDir(cacheDirectoryPath).filePath(
        QStringLiteral("VideoProcessorShaderCache.clear"))),
        "Clear shader cache did not leave a request for the active renderer shutdown path");
    QListWidget* standardShaders = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.standard.items"));
    require(standardShaders->count() == 2,
        "Standard shader fixture did not load");
    require(standardShaders->dragDropMode() == QAbstractItemView::InternalMove,
        "Standard profiles do not support drag reordering");
    require(!standardShaders->item(0)->text().contains(
        QStringLiteral("(Default)")),
        "Standard shaders still display a hard-coded Default role");
    standardShaders->setCurrentRow(0);
    requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.label"))->setText(
            QStringLiteral("Off"));
    require(standardShaders->currentItem()->text() == QStringLiteral("Off"),
        "A root Standard profile named Off was replaced by hard-coded Default text");

    const auto hasExactHelp = [&window](const QString& sentence)
    {
        const QList<QLabel*> labels = window.findChildren<QLabel*>();
        return std::any_of(labels.begin(), labels.end(), [&sentence](QLabel* label)
            { return label->text() == sentence; });
    };
    require(hasExactHelp(QStringLiteral(
        "A single NLS profile can be active.")),
        "The required NLS active-profile explanation is missing");
    require(hasExactHelp(QStringLiteral(
        "Multiple standard shaders profile can be active.")),
        "The required Standard active-profile explanation is missing");
    int debandingRow = -1;
    for (int row = 0; row < standardShaders->count(); ++row)
        if (standardShaders->item(row)->text() == QStringLiteral("Debanding Mild"))
        {
            debandingRow = row;
            break;
        }
    require(debandingRow >= 0, "Debanding default shader did not load");
    standardShaders->setCurrentRow(debandingRow);
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.shortcut"))->text().isEmpty(),
        "A shipped standard shader was assigned a shortcut by default");
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.hlsl_file"))->text() ==
        QStringLiteral("Debanding mild.hlsl"),
        "Standard DirectShow shader file did not load");
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.glsl_file"))->text().isEmpty(),
        "HLSL-only standard shader was given a VP Renderer fallback file");
    QToolButton* standardParameterToggle = requireControl<QToolButton>(window,
        QStringLiteral("config.shader.standard.parameters_toggle"));
    require(!standardParameterToggle->isChecked(),
        "Standard shader custom parameters did not start collapsed");
    standardParameterToggle->click();
    QTableWidget* standardParameters = requireControl<QTableWidget>(window,
        QStringLiteral("config.shader.standard.parameters"));
    require(standardParameters->rowCount() == 1 &&
        standardParameters->item(0, 0)->text() == QStringLiteral("threshold") &&
        standardParameters->item(0, 1)->text() == QStringLiteral("32"),
        "Standard shader custom parameters did not load");
    standardParameters->item(0, 1)->setText(QStringLiteral("28"));
    requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.shortcut"))->setText(QStringLiteral("Ctrl+d"));
    const int standardCountBeforeAdd = standardShaders->count();
    requireControl<QPushButton>(window, QStringLiteral("config.shader.standard.add"))->click();
    require(standardShaders->count() == standardCountBeforeAdd + 1,
        "Add standard shader did not create a shader configuration");
    require(standardShaders->currentItem(),
        "New standard shader was not selected");
    requireControl<QLineEdit>(window, QStringLiteral("config.shader.standard.label"))
        ->setText(QStringLiteral("Temporary Shader"));
    require(standardShaders->currentItem()->text() == QStringLiteral("Temporary Shader"),
        "Standard display-name changes did not update the shared list immediately");
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.shortcut"))->text().isEmpty(),
        "New standard shader unexpectedly received a shortcut");
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.hlsl_file"))->text().isEmpty() &&
        requireControl<QLineEdit>(window,
            QStringLiteral("config.shader.standard.glsl_file"))->text().isEmpty(),
        "New standard shader did not begin with intentionally blank backend files");
    requireControl<QPushButton>(window,
        QStringLiteral("config.shader.standard.move_up"))->click();
    require(standardShaders->currentRow() == 1 &&
        standardShaders->currentItem()->text() == QStringLiteral("Temporary Shader"),
        "Move up did not reorder the selected standard shader profile");
    requireControl<QPushButton>(window, QStringLiteral("config.shader.standard.add"))->click();
    requireControl<QLineEdit>(window, QStringLiteral("config.shader.standard.label"))
        ->setText(QStringLiteral("Transient Shader"));
    require(standardShaders->currentItem()->text() == QStringLiteral("Transient Shader"),
        "Second standard shader profile was not created");
    answerMessageBox(QMessageBox::Yes);
    requireControl<QPushButton>(window, QStringLiteral("config.shader.standard.remove"))->click();
    require(standardShaders->count() == standardCountBeforeAdd + 1,
        "Remove standard shader did not remove the selected named profile");
    standardShaders->setCurrentRow(0);
    answerMessageBox(QMessageBox::Yes);
    requireControl<QPushButton>(window,
        QStringLiteral("config.shader.standard.remove"))->click();
    require(standardShaders->count() == standardCountBeforeAdd,
        "The first Standard profile could not be removed through the shared lifecycle");

    save(window);
    const QByteArray saved = readBytes(path);
    require(saved.contains("[output_display.Default]"),
        "The migrated monitor was not saved under the Display profile family");
    require(!saved.contains("fullscreen_monitor_name:"),
        "The migrated legacy fullscreen monitor key remained in the saved configuration");
    const QList<QByteArray> expected = {
        "capture_device: Decklink Test Device", "capture_input: HDMI",
        "renderer: VP Renderer", "fullscreen: false",
		"profile_change_display_seconds: 0",
        "scene_detect: false",
        "monitor: Test Display", "container_colorspace: BT2020",
        "queue_size: 48", "presentation_queue_depth: 6",
        "shortcut: Ctrl+Q", "sdr_target_nits: 220", "tone_mapping: spline",
        "screen_aspect: 21:10", "vertical_alignment: bottom", "anamorphic_scale: 4:3",
        "automatic_crop: true",
        "crop_narrower_content_to_fill_screen: true",
        "crop_narrower_content_aspect_limit: 2.20:1",
        "crop_wider_content_to_fill_screen: true",
        "crop_wider_content_aspect_limit: 2.76:1",
        "renderer_start_stop_time_method: RATIONAL_RATIONAL", "frame_offset: 75",
        "renderer_primaries: BT2020", "video_conversion: NONE",
        "container_colorspace: REC709", "max_cll: 1200", "max_fall: 450",
        "fullscreen_toggle: Ctrl+F", "config_editor: Ctrl+E",
        "capture_rendered_output: Ctrl+Alt+C", "toggle_noui: Alt+U",
        "reset_stats: Ctrl+F12", "reapply_rules: Ctrl+Alt+R",
        "foreground_only: true",
        "renderer: *", "run: C:\\Tools\\verified-action.cmd 42",
        "enabled: false", "debug: false", "debug_log_retention: 25",
        "label: Verified Stretch", "order: 10", "strength: 0.85", "threshold: 28",
        "shortcut: Ctrl+D", "[shader.standard.New_1]",
        "label: Temporary Shader"
    };
    for (const QByteArray& text : expected)
        require(saved.contains(text), text.constData());
    const int rendererRoot = saved.indexOf("[vprenderer.input_processing]");
    const int rendererRootEnd = saved.indexOf(QByteArray("\n["),
        rendererRoot + 1);
    const QByteArray rendererRootValues = rendererRoot >= 0 ? saved.mid(
        rendererRoot, rendererRootEnd < 0 ? -1 : rendererRootEnd - rendererRoot) :
        QByteArray();
    require(rendererRootValues.contains("video_conversion: V210_TO_P010"),
        "VP Renderer input override was not saved in its independent input-policy section");
    require(saved.indexOf("[shader.nls.protected]") < saved.indexOf("[shader.nls.standard]"),
        "NLS selection order was not persisted through section order");
    require(saved.indexOf("[shader.standard.New_1]") <
        saved.indexOf("[shader.standard.debanding_mild]"),
        "Standard profile execution order was not persisted through section order");

    ConfigEditorWindow reloaded(path, 0, true);
    require(!requireControl<QCheckBox>(reloaded,
        QStringLiteral("config.general.fullscreen"))->isChecked(),
        "General Boolean did not reload");
	require(requireControl<QSpinBox>(reloaded,
		QStringLiteral("config.general.profile_change_display_seconds"))->value() == 0,
		"Disabled profile change display duration did not reload");
    require(requireControl<QSpinBox>(reloaded,
        QStringLiteral("config.queue.queue_size"))->value() == 48,
        "Queue value did not reload");
    require(requireControl<QLineEdit>(reloaded,
        QStringLiteral("config.vprenderer.viewport.screen_aspect"))->text() ==
        QStringLiteral("21:10"), "Viewport value did not reload");
    require(requireControl<QCheckBox>(reloaded,
        QStringLiteral("config.vprenderer.zoom.automatic_crop"))->isChecked(),
        "Automatic black-bar crop did not reload in the Zoom profile");
    require(requireControl<QLineEdit>(reloaded,
        QStringLiteral("config.vprenderer.zoom.crop_narrower_content_aspect_limit"))->text() ==
        QStringLiteral("2.20:1"), "Narrower-content aspect limit did not reload");
    require(requireControl<QLineEdit>(reloaded,
        QStringLiteral("config.vprenderer.zoom.crop_wider_content_aspect_limit"))->text() ==
        QStringLiteral("2.76:1"), "Wider-content aspect limit did not reload");
    require(requireControl<QComboBox>(reloaded,
        QStringLiteral("config.vprenderer.viewport.vertical_alignment"))->currentData().toString() ==
        QStringLiteral("bottom"), "Vertical alignment did not reload");
    require(requireControl<QComboBox>(reloaded,
        QStringLiteral("config.vprenderer.input_processing.video_conversion"))->currentData().toString() ==
        QStringLiteral("V210_TO_P010"), "VP Renderer input override did not reload");
    require(requireControl<QComboBox>(reloaded,
        QStringLiteral("config.directshow.video_conversion"))->currentData().toString() ==
        QStringLiteral("NONE"), "DirectShow input override did not reload");
    require(requireControl<QCheckBox>(reloaded,
        QStringLiteral("config.shortcuts.foreground_only"))->isChecked(),
        "Foreground-only shortcut processing did not reload");
    require(requireControl<QLineEdit>(reloaded,
        QStringLiteral("config.shortcuts.reapply_rules"))->text() ==
        QStringLiteral("Ctrl+Alt+R"), "Re-apply rules shortcut did not reload");
    require(requireControl<QLineEdit>(reloaded,
        QStringLiteral("config.shortcuts.show_profiles"))->text() ==
        QStringLiteral("Ctrl+Alt+P"), "Show profiles shortcut did not reload");
}

void testOsdScreenGeometryScalingRoundTrips()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    {
        ConfigEditorWindow window(path, 0, true);
        auto* control = requireControl<QCheckBox>(window,
            QStringLiteral("config.general.scale_osd"));
        require(!control->isChecked(), "OSD scaling must remain opt-in when omitted");
        require(control->text() == QStringLiteral("Scale OSD with screen geometry"),
            "OSD scaling label does not describe its screen reference");
        require(control->toolTip().contains(QStringLiteral("CIH")) &&
            control->toolTip().contains(QStringLiteral("optical zoom")),
            "OSD scaling does not explain the CIH assumption");
        control->setChecked(true);
        save(window);
    }
    require(readBytes(path).contains("scale_osd: true"),
        "Enabling OSD screen scaling did not persist");
    {
        ConfigEditorWindow window(path, 0, true);
        auto* control = requireControl<QCheckBox>(window,
            QStringLiteral("config.general.scale_osd"));
        require(control->isChecked(), "Enabled OSD scaling did not reload");
        control->setChecked(false);
        save(window);
    }
    require(readBytes(path).contains("scale_osd: false"),
        "Disabling OSD screen scaling did not persist");
    ConfigEditorWindow reloaded(path, 0, true);
    require(!requireControl<QCheckBox>(reloaded,
        QStringLiteral("config.general.scale_osd"))->isChecked(),
        "Disabled OSD scaling did not reload");
}
void testStatsOsdSizeDefaultsAndOptInState()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    {
        ConfigEditorWindow window(path, 0, true);
        auto* scale = requireControl<QCheckBox>(window,
            QStringLiteral("config.general.scale_osd"));
        auto* size = requireControl<QSpinBox>(window,
            QStringLiteral("config.general.stats_osd_size_percent"));
        require(size->value() == 100, "Omitted stats size must use the new standard 100% size");
        require(size->minimum() == 25 && size->maximum() == 250,
            "Stats size must expose the documented whole-percent range");
        require(size->text() == QStringLiteral("100%") && size->singleStep() == 5,
            "Stats size must display whole percent units and useful increments");
        require(size->accessibleName() == QStringLiteral("Stats OSD size"),
            "Stats size accessibility label is missing");
        require(size->toolTip().contains(QStringLiteral("100%")) &&
            size->toolTip().contains(QStringLiteral("standard")) &&
            size->toolTip().contains(QStringLiteral("Screen profiles")),
            "Stats size does not explain its standard geometry reference");
        require(!scale->isChecked() && !size->isEnabled(),
            "Stats size must be disabled while geometry scaling is off");
        scale->setChecked(true);
        require(size->isEnabled(), "Enabling geometry scaling did not enable stats size");
        const QString images = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
        if (!images.isEmpty())
        {
            window.resize(1040, 760); window.show(); window.selectPage(0);
            QApplication::processEvents(); window.grab().save(images + "/stats-osd-standard-size.png");
        }
        save(window);
    }
    require(!readBytes(path).contains("stats_osd_size_percent:"),
        "Displaying the default stats percentage must not create a configuration override");
    ConfigEditorWindow reloaded(path, 0, true);
    auto* size = requireControl<QSpinBox>(reloaded,
        QStringLiteral("config.general.stats_osd_size_percent"));
    require(size->value() == 100 && size->isEnabled(),
        "Omitted stats size or enabled geometry did not reload correctly");
}

void testStatsOsdSizePrecisionAndCommentsSurviveDisableSaveAndReload()
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create stats-size configuration fixture");
    file.write("# Keep the operator's setup notes\n[general]\n"
        "scale_osd: true # Preserve geometry comment\n"
        "stats_osd_size_percent: 132.1875 # Preserve size comment\n"
        "fullscreen: false # Keep unrelated fullscreen preference\n");
    file.close();
    {
        ConfigEditorWindow window(path, 0, true);
        auto* size = requireControl<QSpinBox>(window,
            QStringLiteral("config.general.stats_osd_size_percent"));
        require(size->value() == 88 && size->text() == QStringLiteral("88%") && size->isEnabled(),
            "Legacy fractional calibration must display as a rounded whole UI percentage");
        requireControl<QSpinBox>(window,
            QStringLiteral("config.general.profile_change_display_seconds"))->setValue(7);
        save(window);
    }
    require(readBytes(path).contains("stats_osd_size_percent: 132.1875 # Preserve size comment"),
        "An unrelated edit rewrote the exact saved fractional calibration");
    {
        ConfigEditorWindow window(path, 0, true);
        auto* size = requireControl<QSpinBox>(window,
            QStringLiteral("config.general.stats_osd_size_percent"));
        require(size->value() == 88, "Legacy fractional calibration changed on reopen");
        size->setValue(125);
        auto* scale = requireControl<QCheckBox>(window,
            QStringLiteral("config.general.scale_osd"));
        scale->setChecked(false);
        require(!size->isEnabled() && size->value() == 125,
            "Disabling geometry must keep the stats-size preference");
        save(window);
    }
    const QByteArray saved = readBytes(path);
    require(saved.contains("stats_osd_size_percent: 187.5 # Preserve size comment"),
        "UI 125% must persist legacy calibration 187.5 and its inline comment");
    require(saved.contains("scale_osd: false # Preserve geometry comment") &&
        saved.contains("# Keep the operator's setup notes") &&
        saved.contains("fullscreen: false # Keep unrelated fullscreen preference"),
        "Stats size edit changed unrelated values or comments");
    {
        ConfigEditorWindow reloaded(path, 0, true);
        auto* size = requireControl<QSpinBox>(reloaded,
            QStringLiteral("config.general.stats_osd_size_percent"));
        require(size->value() == 125 && !size->isEnabled(),
            "Disabled whole-percent stats size did not survive save and reopen");
        auto* scale = requireControl<QCheckBox>(reloaded,
            QStringLiteral("config.general.scale_osd"));
        scale->setChecked(true);
        require(size->isEnabled() && size->value() == 125,
            "Re-enabling geometry did not restore the stats-size preference");
        size->setValue(100);
        save(reloaded);
    }
    ConfigEditorWindow finalReload(path, 0, true);
    require(requireControl<QSpinBox>(finalReload,
        QStringLiteral("config.general.stats_osd_size_percent"))->value() == 100,
        "Edited standard stats size did not survive save and reopen");
    require(readBytes(path).contains("stats_osd_size_percent: 150 # Preserve size comment"),
        "UI 100% must write legacy calibration 150 without unnecessary decimal places");
}

void testStatsOsdSizeLegacyStandardAndWholePercentEndpoints()
{
    for (const QByteArray calibration : {QByteArray("150"),QByteArray("150.0000")})
    {
        QTemporaryDir directory;
        const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
        QFile file(path);
        require(file.open(QIODevice::WriteOnly), "Cannot create legacy-standard size fixture");
        file.write("[general]\nscale_osd: true\nstats_osd_size_percent: " + calibration +
            " # Keep exact legacy value\n"); file.close();
        {
            ConfigEditorWindow window(path, 0, true);
            auto* size = requireControl<QSpinBox>(window,
                QStringLiteral("config.general.stats_osd_size_percent"));
            require(size->value() == 100 && size->text() == QStringLiteral("100%"),
                "Legacy 150 calibration must display as new standard 100%");
            requireControl<QSpinBox>(window,
                QStringLiteral("config.general.profile_change_display_seconds"))->setValue(7);
            save(window);
        }
        require(readBytes(path).contains("stats_osd_size_percent: " + calibration +
            " # Keep exact legacy value"), "Unmodified standard calibration spelling was rewritten");
        for (const int display : {25,250})
        {
            {
                ConfigEditorWindow window(path, 0, true);
                requireControl<QSpinBox>(window,
                    QStringLiteral("config.general.stats_osd_size_percent"))->setValue(display);
                save(window);
            }
            const QByteArray expected = display == 25 ? QByteArray("37.5") : QByteArray("375");
            require(readBytes(path).contains("stats_osd_size_percent: " + expected +
                " # Keep exact legacy value"), "Whole-percent endpoint persisted the wrong legacy calibration");
            ConfigEditorWindow reloaded(path, 0, true);
            require(requireControl<QSpinBox>(reloaded,
                QStringLiteral("config.general.stats_osd_size_percent"))->value() == display,
                "Whole-percent endpoint did not reopen correctly");
        }
    }
}

void testRendererSectionTabsRemainSynchronizedDuringRapidClicks()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    window.resize(1120, 760);
    window.show();
    window.selectPage(2);
    QCoreApplication::processEvents();

    QStackedWidget* pages = requireControl<QStackedWidget>(window,
        QStringLiteral("settingsPages"));
    QTabBar* sectionTabs = requireControl<QTabBar>(window,
        QStringLiteral("settingsSectionTabs"));
    require(window.findChildren<QTabBar*>(
        QStringLiteral("settingsSectionTabs")).size() == 1,
        "Grouped settings tabs are not one persistent control");

    const auto clickTab = [](QTabBar* tabs, int tabIndex)
    {
        const QPoint point = tabs->tabRect(tabIndex).center();
        const QPoint globalPoint = tabs->mapToGlobal(point);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(point),
            QPointF(globalPoint), Qt::LeftButton, Qt::LeftButton,
            Qt::NoModifier);
        QApplication::sendEvent(tabs, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point),
            QPointF(globalPoint), Qt::LeftButton, Qt::NoButton,
            Qt::NoModifier);
        QApplication::sendEvent(tabs, &release);
    };
    const auto requireTabs = [sectionTabs](const QStringList& expected)
    {
        QStringList actual;
        for (int index = 0; index < sectionTabs->count(); ++index)
            actual.push_back(sectionTabs->tabText(index));
        require(actual == expected,
            "Persistent grouped tab labels changed unexpectedly");
    };
    const auto requirePage = [&window, pages](QTabBar* tabs, int tabIndex,
        int pageIndex, const QString& title, const QString& sentinelName)
    {
        require(tabs->currentIndex() == tabIndex,
            "Grouped tab selection is stale");
        require(pages->currentIndex() == pageIndex,
            "Grouped page content did not follow its selected tab");
        QLabel* pageTitle = pages->currentWidget()->findChild<QLabel*>(
            QStringLiteral("pageTitle"));
        require(pageTitle && pageTitle->text() == title,
            QStringLiteral("Page %1 title: expected %2, got %3")
                .arg(pageIndex).arg(title, pageTitle ? pageTitle->text() : QStringLiteral("<missing>"))
                .toStdString().c_str());
        QWidget* sentinel = requireControl<QWidget>(*pages->currentWidget(), sentinelName);
        if (!pages->currentWidget()->isAncestorOf(sentinel) ||
            !sentinel->isVisibleTo(&window))
            throw std::runtime_error(QStringLiteral(
                "Grouped page displayed content does not match tab %1 (%2): descendant=%3 visible=%4")
                .arg(tabIndex).arg(title)
                .arg(pages->currentWidget()->isAncestorOf(sentinel))
                .arg(sentinel->isVisibleTo(&window)).toStdString());
    };
    const auto navigationButton = [&window](const QString& text)
    {
        for (QPushButton* button : window.findChildren<QPushButton*>())
            if (button->property("nav").toBool() && button->text() == text)
                return button;
        return static_cast<QPushButton*>(nullptr);
    };
    struct ExpectedPage
    {
        int tabIndex;
        int pageIndex;
        const char* title;
        const char* sentinel;
    };
    const auto runSequence = [sectionTabs, clickTab, requirePage](
        const std::vector<ExpectedPage>& sequence)
    {
        for (const ExpectedPage& expected : sequence)
        {
            clickTab(sectionTabs, expected.tabIndex);
            requirePage(sectionTabs, expected.tabIndex, expected.pageIndex,
                QString::fromLatin1(expected.title),
                QString::fromLatin1(expected.sentinel));
        }
    };

    requireTabs({ QStringLiteral("Tone Mapping"), QStringLiteral("Color / Output"),
        QStringLiteral("Scaling / Quality"),
        QStringLiteral("Screen"), QStringLiteral("Zoom"), QStringLiteral("Subtitles"),
        QStringLiteral("Motion"), QStringLiteral("Input Processing") });
    runSequence({
        { 1, 16, "Color / Output", "config.vprenderer.color.profiles" },
        { 3, 4, "Screen", "config.vprenderer.viewport.profiles" },
        { 4, 18, "Zoom", "config.vprenderer.zoom.crop_narrower_content_to_fill_screen" },
        { 5, 19, "Subtitles", "config.vprenderer.subtitles.profiles" },
        { 6, 21, "Motion", "config.vprenderer.motion.profiles" },
        { 7, 11, "Input processing", "config.vprenderer.input_processing.video_conversion" },
        { 1, 16, "Color / Output", "config.vprenderer.color.profiles" },
        { 2, 17, "Scaling / Quality", "config.vprenderer.scaling.profiles" },
        { 0, 2, "Tone Mapping", "config.vprenderer.profiles" },
        { 5, 19, "Subtitles", "config.vprenderer.subtitles.profiles" },
        { 6, 21, "Motion", "config.vprenderer.motion.profiles" },
        { 7, 11, "Input processing", "config.vprenderer.input_processing.video_conversion" },
        { 4, 18, "Zoom", "config.vprenderer.zoom.crop_narrower_content_to_fill_screen" },
        { 3, 4, "Screen", "config.vprenderer.viewport.profiles" },
        { 1, 16, "Color / Output", "config.vprenderer.color.profiles" },
        { 2, 17, "Scaling / Quality", "config.vprenderer.scaling.profiles" },
        { 0, 2, "Tone Mapping", "config.vprenderer.profiles" }
    });
    require(navigationButton(QStringLiteral("VP Renderer")) &&
        navigationButton(QStringLiteral("VP Renderer"))->isChecked(),
        "VP Renderer child page lost its parent navigation selection");
    window.selectPage(4);
    QListWidget* screenProfiles = requireControl<QListWidget>(*pages->widget(4),
        QStringLiteral("config.vprenderer.viewport.profiles"));
    if (screenProfiles->count() > 1)
        screenProfiles->setCurrentRow(1);
    const QString selectedScreenProfile = screenProfiles->currentItem() ?
        screenProfiles->currentItem()->data(Qt::UserRole).toString() : QString();
    window.selectPage(18);
    QListWidget* zoomProfiles = requireControl<QListWidget>(*pages->widget(18),
        QStringLiteral("config.vprenderer.zoom.profiles"));
    require(zoomProfiles->currentItem(), "Zoom profiles did not initialize");
    if (zoomProfiles->count() > 1)
        zoomProfiles->setCurrentRow(zoomProfiles->count() - 1);
    window.selectPage(4);
    require(screenProfiles->currentItem() &&
        screenProfiles->currentItem()->data(Qt::UserRole).toString() == selectedScreenProfile,
        "Selecting a Zoom profile changed the selected Screen profile");

    window.selectPage(3);
    requireTabs({ QStringLiteral("General"), QStringLiteral("Input Processing") });
    runSequence({
        { 1, 12, "Input processing", "config.directshow.video_conversion" },
        { 0, 3, "General", "config.directshow.frame_offset.auto" },
        { 1, 12, "Input processing", "config.directshow.video_conversion" },
        { 0, 3, "General", "config.directshow.frame_offset.auto" }
    });
    require(navigationButton(QStringLiteral("DirectShow")) &&
        navigationButton(QStringLiteral("DirectShow"))->isChecked(),
        "DirectShow child page lost its parent navigation selection");

    window.selectPage(8);
    requireTabs({ QStringLiteral("Setup"), QStringLiteral("Standard"),
        QStringLiteral("NLS") });
    runSequence({
        { 2, 9, "NLS", "config.shader.nls.modes" },
        { 1, 8, "Standard", "config.shader.standard.items" },
        { 0, 14, "Shaders", "config.shader.cache.clear" },
        { 2, 9, "NLS", "config.shader.nls.modes" },
        { 1, 8, "Standard", "config.shader.standard.items" }
    });
    require(navigationButton(QStringLiteral("Shaders")) &&
        navigationButton(QStringLiteral("Shaders"))->isChecked(),
        "Shader child page lost its parent navigation selection");

    window.selectPage(15);
    requireTabs({ QStringLiteral("Setup"), QStringLiteral("Shortcuts") });
    runSequence({
        { 1, 6, "Shortcuts", "config.shortcuts.fullscreen_toggle" },
        { 0, 15, "Shortcuts", "config.shortcuts.foreground_only" },
        { 1, 6, "Shortcuts", "config.shortcuts.fullscreen_toggle" }
    });
    require(navigationButton(QStringLiteral("Shortcuts")) &&
        navigationButton(QStringLiteral("Shortcuts"))->isChecked(),
        "Shortcuts child page lost its parent navigation selection");
    require(!sectionTabs->drawBase(),
        "Persistent grouped tabs restored the native white tab-bar base");
}

void testEmptyStandardShadersCanCreateFirstShader()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.selectPage(8);
    QTabBar* shaderSections = requireControl<QTabBar>(window,
        QStringLiteral("settingsSectionTabs"));
    require(shaderSections->tabText(0) == QStringLiteral("Setup") &&
        shaderSections->tabText(1) == QStringLiteral("Standard") &&
        shaderSections->currentIndex() == 1,
        "Standard shader editing is not the selected shader section");
    window.show();
    QCoreApplication::processEvents();
    QListWidget* standardShaders = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.standard.items"));
    require(standardShaders->count() == 0,
        "The editor synthesized a Standard profile that is not configured");

    requireControl<QPushButton>(window, QStringLiteral("config.shader.standard.add"))->click();
    require(standardShaders->count() == 1 && standardShaders->currentItem(),
        "The first Standard shader was not created and selected");
    requireControl<QLineEdit>(window, QStringLiteral("config.shader.standard.label"))
        ->setText(QStringLiteral("My First Shader"));
    require(standardShaders->currentItem()->text().startsWith(
        QStringLiteral("My First Shader")),
        "The first Standard shader name did not update immediately");
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.shortcut"))->text().isEmpty(),
        "The first Standard shader unexpectedly received a shortcut");

    save(window);
    const QByteArray saved = readBytes(path);
    require(!saved.contains("[shader.standard]\ntype: multi"),
        "Creating a profile recreated the obsolete fixed Standard root");
    const int sectionStart = saved.indexOf("[shader.standard.New_1]");
    const int sectionEnd = saved.indexOf(QByteArray("\n["), sectionStart + 1);
    const QByteArray created = sectionStart >= 0 ? saved.mid(sectionStart,
        sectionEnd < 0 ? -1 : sectionEnd - sectionStart) : QByteArray();
    require(created.contains("shader_type: custom") &&
        created.contains("label: My First Shader") &&
        !created.contains("shortcut:") && !created.contains("when:"),
        "The first Standard shader did not save as a clean opt-in custom shader");
}

void testTwoColumnCardsShareRowHeight()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    window.resize(1200, 800);
    window.show();
    QCoreApplication::processEvents();

    QStackedWidget* pages = requireControl<QStackedWidget>(window,
        QStringLiteral("settingsPages"));
    const auto card = [](QWidget* page, const QString& title) -> QFrame*
    {
        for (QLabel* label : page->findChildren<QLabel*>())
            if (label->property("cardTitle").toBool() && label->text() == title)
                return qobject_cast<QFrame*>(label->parentWidget());
        throw std::runtime_error(("Missing card: " + title).toStdString());
    };
    QFrame* hardware = card(pages->widget(0), QStringLiteral("Hardware"));
    QFrame* behavior = card(pages->widget(0), QStringLiteral("General behavior"));
    QFrame* renderer = card(pages->widget(0), QStringLiteral("Renderer"));
    QFrame* input = card(pages->widget(0), QStringLiteral("Input processing"));
    require(hardware->height() == behavior->height() && hardware->y() == behavior->y(),
        "The first two-column card row is not height-aligned");
    require(renderer->height() == input->height() && renderer->y() == input->y(),
        "The second two-column card row is not height-aligned");
    require((hardware->layout()->alignment() & Qt::AlignTop) != 0 &&
        (renderer->layout()->alignment() & Qt::AlignTop) != 0,
        "Two-column card contents are not top-justified");
    require(hardware->findChild<QComboBox*>(
        QStringLiteral("config.general.renderer")) == nullptr &&
        renderer->findChild<QComboBox*>(
        QStringLiteral("config.general.renderer")) != nullptr,
        "The renderer selector was not moved from Hardware to Renderer");
    require(renderer->findChild<QCheckBox*>(
        QStringLiteral("config.general.hide_legacy_renderers")) != nullptr,
        "Renderer does not contain the Hide legacy renderers checkbox");
    QCheckBox* videoOnly = requireControl<QCheckBox>(window,
        QStringLiteral("config.general.noui"));
    require(videoOnly->text() == QStringLiteral("Start as Video Only"),
        "The Video Only startup checkbox does not use its explicit label");

    pages->setCurrentIndex(6);
    QCoreApplication::processEvents();
    QFrame* application = card(pages->widget(6), QStringLiteral("Application"));
    QFrame* capture = card(pages->widget(6), QStringLiteral("Capture & renderer"));
    require(application->height() == capture->height() &&
        application->y() == capture->y(),
        "The Shortcuts cards are not height-aligned");
    require((application->layout()->alignment() & Qt::AlignTop) != 0 &&
        (capture->layout()->alignment() & Qt::AlignTop) != 0,
        "The Shortcuts card contents are not top-justified");
    QLineEdit* populatedShortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.capture_3"));
    QLineEdit* emptyShortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.video_conversion_off"));
    require(populatedShortcut->width() == emptyShortcut->width() &&
        populatedShortcut->minimumWidth() == emptyShortcut->minimumWidth() &&
        populatedShortcut->maximumWidth() == emptyShortcut->maximumWidth(),
        "Empty shortcut editors do not retain the populated field width");
    QStringList shortcutLabels;
    for (QLabel* label : pages->widget(6)->findChildren<QLabel*>())
        shortcutLabels.append(label->text());
    require(shortcutLabels.contains(QStringLiteral("Screenshot")) &&
        shortcutLabels.contains(QStringLiteral("Re-apply rules")) &&
        shortcutLabels.contains(QStringLiteral("Show profiles")) &&
        !shortcutLabels.contains(QStringLiteral("Capture rendered output")) &&
        shortcutLabels.contains(QStringLiteral("Video conversion off")) &&
        shortcutLabels.contains(QStringLiteral("V210 to P010 conversion")) &&
        !shortcutLabels.contains(QStringLiteral("Active renderer: conversion off")) &&
        !shortcutLabels.contains(QStringLiteral("Active renderer: V210 to P010")),
        "Shared video-conversion shortcuts do not use compact renderer-neutral labels");
}

void testInheritedRendererInputSelectorsUseEffectiveLabels()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    selectData(requireControl<QComboBox>(window, "config.general.video_conversion"), "V210_TO_P010");
    selectData(requireControl<QComboBox>(window, "config.general.hdr_colorspace"), "FOLLOW_INPUT_LLDV");
    selectData(requireControl<QComboBox>(window, "config.directshow.video_conversion"), QString());
    selectData(requireControl<QComboBox>(window, "config.directshow.hdr_colorspace"), QString());
    const auto verifyInherited = [&window](const QString& objectName,
        const QString& expectedText)
    {
        QComboBox* combo = requireControl<QComboBox>(window, objectName);
        require(combo->currentData().toString().isEmpty(),
            "An inherited input setting must retain its empty override value");
        require(combo->currentText() == expectedText,
            QStringLiteral("An inherited input setting did not identify its effective value: %1 is '%2', expected '%3'")
                .arg(objectName, combo->currentText(), expectedText).toStdString().c_str());
        require(combo->property("inherited").toBool(),
            "An inherited input setting is not styled as inherited");
    };
    verifyInherited(QStringLiteral("config.directshow.video_conversion"),
        QStringLiteral("Inherited: V210 to P010"));
    verifyInherited(QStringLiteral("config.vprenderer.input_processing.video_conversion"),
        QStringLiteral("Inherited: V210 to P010"));
    verifyInherited(QStringLiteral("config.directshow.hdr_colorspace"),
        QStringLiteral("Inherited: Follow input (LLDV)"));

    QComboBox* override = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.input_processing.hdr_colorspace"));
    selectData(override, QStringLiteral("FOLLOW_INPUT"));
    require(override->itemText(0) == QStringLiteral("Inherited: Follow input (LLDV)"),
        "The inherit choice did not identify General's effective value beside an override");
}

void testInheritedRendererInputSelectorsRefreshWithGeneral()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    selectData(requireControl<QComboBox>(window, "config.directshow.container_colorspace"), QString());
    selectData(requireControl<QComboBox>(window, "config.directshow.hdr_luminance"), QString());
    QComboBox* generalContainer = requireControl<QComboBox>(window,
        QStringLiteral("config.general.container_colorspace"));
    selectData(generalContainer, QString());
    for (const QString& objectName : { QStringLiteral("config.directshow.container_colorspace"),
        QStringLiteral("config.vprenderer.input_processing.container_colorspace") })
    {
        QComboBox* inherited = requireControl<QComboBox>(window, objectName);
        require(inherited->currentData().toString().isEmpty() &&
            inherited->currentText() == QStringLiteral("Inherited: Follow input"),
            "An inherited container policy did not expose General's Follow input value");
    }

    QComboBox* generalHdr = requireControl<QComboBox>(window,
        QStringLiteral("config.general.hdr_luminance"));
    selectData(generalHdr, QStringLiteral("FOLLOW_INPUT"));
    for (const QString& objectName : { QStringLiteral("config.directshow.hdr_luminance"),
        QStringLiteral("config.vprenderer.input_processing.hdr_luminance") })
    {
        QComboBox* inherited = requireControl<QComboBox>(window, objectName);
        require(inherited->currentData().toString().isEmpty() &&
            inherited->currentText() == QStringLiteral("Inherited: Follow input"),
            "An inherited HDR policy did not refresh after its General value changed");
    }

    QComboBox* hdrOverride = requireControl<QComboBox>(window,
        QStringLiteral("config.directshow.hdr_colorspace"));
    selectData(hdrOverride, QStringLiteral("FOLLOW_INPUT_LLDV"));
    QComboBox* generalColor = requireControl<QComboBox>(window,
        QStringLiteral("config.general.hdr_colorspace"));
    selectData(generalColor, QStringLiteral("FOLLOW_INPUT"));
    require(hdrOverride->itemText(0) == QStringLiteral("Inherited: Follow input"),
        "The inherit choice did not refresh beside an active renderer override");
}

void testSdrGammaAdjustmentLabelsAndPersistence()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    {
        ConfigEditorWindow window(path, 0, true);
        auto* adjustment = requireControl<QCheckBox>(window, "config.vprenderer.color.sdr_adjust_gamma");
        auto* desired = requireControl<QComboBox>(window, "config.vprenderer.color.sdr_input_transfer");
        require(window.findChild<QWidget*>("config.vprenderer.color.calibration_lut_input_gamma") == nullptr,
            "Color / Output still exposes a saved LUT compatibility control");
        require(requireControl<QComboBox>(window, "config.vprenderer.color.hdr_tone_map_target_gamma")->accessibleName() == "HDR LUT input gamma",
            "Rendering HDR target gamma label is unclear");
        require(adjustment->accessibleName() == "Enable SDR gamma processing", "Missing gamma checkbox label");
        const int automatic = desired->findData("AUTO", Qt::UserRole, Qt::MatchFixedString);
        if (automatic >= 0)
            require(!(desired->model()->flags(desired->model()->index(automatic, 0)) & Qt::ItemIsEnabled),
                "Saved automatic assumption is offered as a new choice");
        adjustment->setCheckState(Qt::Checked);
        require(desired->isEnabled(), "Desired gamma disabled with processing on");
        adjustment->setCheckState(Qt::Unchecked);
        require(desired->isEnabled(), "Expected source gamma must remain enabled with display conversion off");
        save(window);
    }
    require(readBytes(path).contains("sdr_adjust_gamma: passthrough"), "Unchecked checkbox did not save passthrough");
    {
        ConfigEditorWindow window(path, 0, true);
        require(requireControl<QCheckBox>(window, "config.vprenderer.color.sdr_adjust_gamma")->checkState() == Qt::Unchecked,
            "Pass-through did not reload unchecked");
    }
    for (const QByteArray mode : { QByteArray("off"), QByteArray("AUTO") })
    {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "Cannot write beta fixture");
        file.write("[general]\nrenderer: VP Renderer\n[vprenderer.Default]\nquality: high\n"
            "[vprenderer.color.First]\nsdr_adjust_gamma: " + mode +
            "\nsdr_input_transfer: AUTO\noutput_gamma: bt1886 # preserve calibration comment\n"
            "hdr_tone_map_target_gamma: bt1886\n"
            "[vprenderer.color.Second]\noutput_gamma: 2.2\n");
        file.close();
        ConfigEditorWindow window(path, 0, true);
        auto* adjustment = requireControl<QCheckBox>(window, "config.vprenderer.color.sdr_adjust_gamma");
        require(adjustment->checkState() == Qt::Unchecked, "Beta adjustment was not normalized");
        require(requireControl<QComboBox>(window, "config.vprenderer.color.output_gamma")->currentData() == "2.4",
            "BT.1886 display gamma was not translated");
        requireControl<QListWidget>(window, "config.vprenderer.color.profiles")->setCurrentRow(1);
        require(adjustment->checkState() == Qt::Unchecked, "Inherited adjustment was not normalized");
        save(window);
        const auto saved = readBytes(path);
        require(saved.contains("sdr_adjust_gamma: passthrough") && saved.contains("sdr_input_transfer: 2.4") &&
            saved.contains("output_gamma: 2.4 # preserve calibration comment") &&
            saved.contains("hdr_tone_map_target_gamma: 2.4") && saved.contains("# SDR gamma update:"),
            "Beta normalization or its report did not persist");
        ConfigEditorWindow reloaded(path, 0, true);
        require(!hasPendingConfigurationChanges(reloaded), "Migration repeats on reload");
    }

}

void testCalibrationControlsFollowConfirmedRuntimeLut()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    auto* vp = requireControl<QRadioButton>(window, "config.vprenderer.color.calibration_method.vp");
    auto* lut = requireControl<QRadioButton>(window, "config.vprenderer.color.calibration_method.lut");
    auto* display = requireControl<QComboBox>(window, "config.vprenderer.color.output_gamma");
    auto* source = requireControl<QComboBox>(window, "config.vprenderer.color.sdr_input_transfer");
    auto* response = requireControl<QComboBox>(window, "config.vprenderer.color.sdr_response");
    auto* hdr = requireControl<QComboBox>(window, "config.vprenderer.color.hdr_tone_map_target_gamma");
    auto* fallback = requireControl<QPushButton>(window, "config.vprenderer.color.edit_fallback");
    auto* status = requireControl<QLabel>(window, "config.vprenderer.color.lut_attachment_status");
    auto* gamutLabel = requireControl<QLabel>(window, "config.vprenderer.color.target_primaries.label");
    window.selectPage(16);
    window.resize(1500, 1100);
    window.show();
    QCoreApplication::processEvents();
    vp->click();
    selectData(display, "2.2");
    selectData(response, "2.4");
    require(source->currentData().toString() == "2.4", "Combined SDR gamma failed to set the reference");
    selectData(response, "passthrough");
    require(source->currentData().toString() == "2.4", "No gamma adjustment discarded the remembered gamma");
    save(window);
    require(readBytes(path).contains("sdr_adjust_gamma: passthrough"), "No-adjustment choice did not persist");
    selectData(response, "2.4");
    require(display->isVisibleTo(&window) && response->isVisibleTo(&window) && !source->isVisibleTo(&window) &&
        !hdr->isVisibleTo(&window) && gamutLabel->text() == "Display calibrated gamut",
        "VP mode is not a compact display-only editor");
    const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    const auto captureCalibration = [&](const QString& file)
    {
        auto* section = requireControl<QWidget>(window, "rendererSection.calibration.content")->parentWidget();
        for (QWidget* parent = section->parentWidget(); parent; parent = parent->parentWidget())
            if (auto* scroll = qobject_cast<QScrollArea*>(parent)) { scroll->ensureWidgetVisible(section); break; }
        QCoreApplication::processEvents();
        window.grab().copy(QRect(section->mapTo(&window, QPoint()), section->size())).save(file);
    };

    if (!captures.isEmpty())
    {
        QCoreApplication::processEvents();
        captureCalibration(captures + "/vp.png");
    }
    auto* calibrationSection = requireControl<QWidget>(window, "rendererSection.calibration.content");
    auto* gamut = requireControl<QComboBox>(window, "config.vprenderer.color.target_primaries");
    const int valueColumn = gamut->mapTo(calibrationSection, QPoint()).x();
    lut->click();
    QCoreApplication::processEvents();
    require(gamut->mapTo(calibrationSection, QPoint()).x() == valueColumn, "Changing calibration mode shifted the value column");
    require(lut->isChecked() && !vp->isChecked(), "Calibration radio buttons are not exclusive");
    require(!display->isVisibleTo(&window) && !response->isVisibleTo(&window) && source->isVisibleTo(&window) &&
        hdr->isVisibleTo(&window) && gamutLabel->text() == "LUT input gamut", "LUT mode retained irrelevant display controls");
    selectData(hdr, "2.2");
    require(source->currentData().toString() == "2.4", "HDR LUT gamma changed the SDR reference");
    auto* sdrLutGamma = requireControl<QComboBox>(window, "config.vprenderer.color.sdr_lut_input_gamma");
    require(sdrLutGamma->currentText() == "No gamma conversion",
        "Omitted SDR LUT gamma has an ambiguous or HDR-specific default label");
    if (!captures.isEmpty())
    {
        QCoreApplication::processEvents();
        captureCalibration(captures + "/lut.png");
    }
    save(window);
    const QByteArray beforeLive = readBytes(path);
    const quint64 identity = ConfigurationIdentity::FromText(beforeLive.toStdString());
    const QString color = display->property("profileSection").toString();
    const QString rendering = requireControl<QLineEdit>(window, "config.vprenderer.sdr_target_nits")->property("profileSection").toString();
    for (bool attached : { false, true })
        for (bool hdrSource : { false, true })
        {
            window.setCalibrationStatusForTesting(true, attached, identity, path, rendering, color, hdrSource);
            require(!display->isVisibleTo(&window) && !response->isVisibleTo(&window) &&
                source->isEnabled() && hdr->isEnabled(), "Playback state changed the LUT editing layout");
            require(status->text().contains(attached ? "Attached" : "Not attached"), "Confirmed LUT status is incorrect");
        }
    window.setCalibrationStatusForTesting(false, false, 0, path, rendering, color, false);
    require(status->text().contains("unavailable"), "Unavailable status is reported as LUT failure");
    fallback->click();
    require(display->isVisibleTo(&window) && response->isVisibleTo(&window) && lut->isChecked(),
        "Fallback editing switched mode or left the fallback inaccessible");
    require(display->isEnabled() && response->isEnabled(), "Runtime attachment blocked editing fallback settings");
    fallback->click();
    require(!hasPendingConfigurationChanges(window), "Opening fallback marked the config dirty");
    require(readBytes(path) == beforeLive, "Changing live status or opening fallback rewrote configuration");
    vp->click();
    require(response->currentData().toString() == "2.4" && display->currentData().toString() == "2.2" &&
        hdr->currentData().toString() == "2.2", "Switching modes lost independent gamma values");
    save(window);
    ConfigEditorWindow reloaded(path, 0, true);
    require(requireControl<QRadioButton>(reloaded, "config.vprenderer.color.calibration_method.vp")->isChecked() &&
        requireControl<QComboBox>(reloaded, "config.vprenderer.color.sdr_response")->currentData().toString() == "2.4",
        "Radio mode or combined SDR gamma failed save/reload");
    auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.color.profiles");
    require(profiles->count() > 1, "Fixture lacks an inherited calibration profile");
    profiles->setCurrentRow(1);
    selectData(response, "2.6");
    require(requireControl<QPushButton>(window, "applyConfiguration")->isEnabled(),
        (QStringLiteral("Named gamma edit could not save: ") + requireControl<QLabel>(window, "configurationStatus")->text()).toStdString().c_str());
    save(window);
    selectData(response, "__inherit");
    require(requireControl<QPushButton>(window, "applyConfiguration")->isEnabled(),
        (QStringLiteral("Restoring inheritance could not save: ") + requireControl<QLabel>(window, "configurationStatus")->text()).toStdString().c_str());
    save(window);
    require(response->currentData().toString() == "2.4", "Combined SDR response did not restore profile inheritance");
    requireControl<QPushButton>(window, "config.vprenderer.color.luminance_link")->click();
    require(requireControl<QStackedWidget>(window, "settingsPages")->currentIndex() == 2 &&
        requireControl<QToolButton>(window, "rendererSection.toneMapping")->isChecked(), "Luminance link did not reveal Rendering controls");
}

void testIndependentSdrLutGamma()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    {
        ConfigEditorWindow window(path, 0, true);
        auto combo = [&](const char* key) { return requireControl<QComboBox>(window, QString("config.vprenderer.color.") + key); };
        require(combo("sdr_response")->currentData() == "passthrough", "Fresh SDR conversion is not opt-in");
        for (const char* key : { "sdr_response", "sdr_input_transfer", "output_gamma", "hdr_tone_map_target_gamma", "sdr_lut_input_gamma" })
            require(combo(key)->findData("bt1886") < 0, "BT.1886 remains selectable");
        auto* lutGamma = combo("sdr_lut_input_gamma");
        auto* hdrGamma = combo("hdr_tone_map_target_gamma");
        require(lutGamma->currentData() == "passthrough", "SDR LUT conversion is not opt-in");
        requireControl<QRadioButton>(window, "config.vprenderer.color.calibration_method.lut")->click();
        QCoreApplication::processEvents();
        require(!lutGamma->isHidden(), "LUT mode does not expose SDR LUT input gamma");
        selectData(combo("sdr_input_transfer"), "2.4");
        selectData(lutGamma, "2.2");
        selectData(hdrGamma, "2.6");
        require(combo("sdr_input_transfer")->currentData() == "2.4" && lutGamma->currentData() == "2.2",
            "HDR edit changed the SDR contract");
        selectData(lutGamma, "2.4");
        require(hdrGamma->currentData() == "2.6", "SDR edit changed HDR gamma");
        selectData(lutGamma, "2.2");
        save(window);
    }
    const auto saved = readBytes(path);
    require(saved.contains("sdr_lut_input_gamma: 2.2") && saved.contains("hdr_tone_map_target_gamma: 2.6") &&
        saved.contains("sdr_input_transfer: 2.4"), "Separate gamma settings did not persist");
    ConfigEditorWindow reloaded(path, 0, true);
    require(requireControl<QComboBox>(reloaded, "config.vprenderer.color.sdr_lut_input_gamma")->currentData() == "2.2",
        "SDR LUT gamma failed to reload");
}

void testCalibrationProfileOwnsLutAndHdrGamma()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create calibration ownership fixture");
    file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
        "[vprenderer.Default]\nquality: high\nsdr_target_nits: 100\nsdr_black_nits: 0\n"
        "[vprenderer.Other]\nquality: fast\n"
        "[vprenderer.color.First]\ntarget_primaries: rec709\ncalibration_lut_enabled: true\n"
        "calibration_lut_bt709: luts/First.cube\ncalibration_lut_p3_d65: none\n"
        "calibration_lut_bt2020: none\nhdr_tone_map_target_gamma: 2.2\n"
        "[vprenderer.color.Second]\ntarget_primaries: p3_d65\ncalibration_lut_enabled: false\n"
        "calibration_lut_bt709: none\ncalibration_lut_p3_d65: luts/Second.cube\n"
        "hdr_tone_map_target_gamma: 2.4\n"
        "[vprenderer.color.Third]\ntarget_primaries: bt2020\ncalibration_lut_enabled: false\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* pages = requireControl<QStackedWidget>(window, "settingsPages");
    auto* colorProfiles = requireControl<QListWidget>(window, "config.vprenderer.color.profiles");
    auto* renderingProfiles = requireControl<QListWidget>(window, "config.vprenderer.profiles");
    auto* enabled = requireControl<QCheckBox>(window, "config.vprenderer.color.calibration_lut_enabled");
    auto* slot = requireControl<QComboBox>(window, "config.vprenderer.color.calibration_lut_bt709");
    auto* p3 = requireControl<QComboBox>(window, "config.vprenderer.color.calibration_lut_p3_d65");
    auto* gamma = requireControl<QComboBox>(window, "config.vprenderer.color.hdr_tone_map_target_gamma");
    auto* section = requireControl<QWidget>(window, "rendererSection.calibration.content");
    require(pages->widget(16)->isAncestorOf(section) && section->isAncestorOf(gamma),
        "Calibration LUTs and their HDR input gamma are not in one Color / Output section");
    require(pages->widget(2)->findChild<QWidget*>("rendererSection.calibration.content") == nullptr &&
        window.findChild<QWidget*>("config.vprenderer.hdr_tone_map_target_gamma") == nullptr &&
        window.findChild<QWidget*>("config.vprenderer.calibration_lut_enabled") == nullptr,
        "Rendering still exposes a duplicate calibration control");
    require(pages->widget(2)->isAncestorOf(requireControl<QLineEdit>(window, "config.vprenderer.sdr_target_nits")) &&
        pages->widget(2)->isAncestorOf(requireControl<QLineEdit>(window, "config.vprenderer.sdr_black_nits")),
        "General tone-map luminance controls moved away from Rendering");
    QCoreApplication::processEvents();
    require(enabled->isChecked() && slot->isEnabled() && slot->currentData().toString() == "luts/First.cube" &&
        gamma->isEnabled() && gamma->currentData().toString() == "2.2", "First calibration profile did not load its complete contract");
    renderingProfiles->setCurrentRow(1);
    require(slot->currentData().toString() == "luts/First.cube" && gamma->currentData().toString() == "2.2",
        "Selecting Rendering changed the Color calibration contract");
    colorProfiles->setCurrentRow(1);
    require(!enabled->isChecked() && !slot->isEnabled() && slot->currentData().toString() == "none" &&
        p3->currentData().toString() == "luts/Second.cube" && !gamma->isEnabled() && gamma->currentData().toString() == "2.4",
        "Second calibration profile did not switch files, enablement and HDR gamma together");
    colorProfiles->setCurrentRow(2);
    require(!enabled->isChecked() && !slot->isEnabled() && !gamma->isEnabled(),
        "Switching between disabled profiles re-enabled LUT controls");
    require(slot->currentData().toString().isEmpty() && slot->property("effectiveValue").toString() == "luts/First.cube",
        "A omitted LUT slot did not inherit from the default Color profile");
    enabled->click();
    selectData(slot, "none");
    save(window);
    ConfigEditorWindow reloaded(path, 0, true);
    requireControl<QListWidget>(reloaded, "config.vprenderer.color.profiles")->setCurrentRow(2);
    auto* reloadedSlot = requireControl<QComboBox>(reloaded, "config.vprenderer.color.calibration_lut_bt709");
    require(reloadedSlot->currentData().toString() == "none" && reloadedSlot->currentText() == "None",
        "Explicit None resurrected the inherited LUT after saving");
    ConfigEditorCore::ConfigDocument saved;
    std::wstring error;
    require(saved.Load(path.toStdWString(), error), "Cannot read saved calibration ownership fixture");
    require(saved.Get("vprenderer.color.Third", "calibration_lut_bt709") == "none" &&
        saved.Get("vprenderer.color.Second", "calibration_lut_p3_d65") == "luts/Second.cube" &&
        saved.Get("vprenderer.Default", "hdr_tone_map_target_gamma").empty() &&
        saved.Get("vprenderer.Other", "calibration_lut_enabled").empty(),
        "Saving leaked calibration values into Rendering or discarded another profile's LUT");
}

void testHdrTargetGammaLoadsPriorInputAliases()
{
    for (const QByteArray prior : { QByteArray("display"), QByteArray("2.4") })
    {
        QTemporaryDir directory;
        const QString path = directory.filePath("VideoProcessor.cfg");
        QFile file(path);
        require(file.open(QIODevice::WriteOnly), "Cannot create prior LUT input fixture");
        file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
            "[vprenderer.Default]\nquality: high\ncalibration_lut_input_transfer: " + prior +
            "\n[vprenderer.Other]\nquality: high\n[vprenderer.color.Default]\n"
            "sdr_target_primaries: p3_d65\noutput_gamma: 2.2\ncalibration_lut_input_gamma: 2.6\n[vprenderer.color.Other]\noutput_gamma: 2.4\n");
        file.close();
        ConfigEditorWindow window(path, 0, true);
        auto* hdr = requireControl<QComboBox>(window, "config.vprenderer.color.hdr_tone_map_target_gamma");
        const QString expected = prior == "display" ? QStringLiteral("2.2") : QStringLiteral("2.4");
        require(hdr->currentData().toString() == expected, "Prior Rendering LUT input did not load as explicit HDR gamma");
        auto* gamut = requireControl<QComboBox>(window, "config.vprenderer.color.target_primaries");
        require(gamut->currentData().toString().compare("p3_d65", Qt::CaseInsensitive) == 0,
            "Prior target primaries did not load in Target gamut");
        requireControl<QListWidget>(window, "config.vprenderer.color.profiles")->setCurrentRow(1);
        require(hdr->property("effectiveValue").toString() == expected, "Prior input gamma inheritance was lost");
        selectData(hdr, "2.6");
        save(window);
        const QByteArray saved = readBytes(path);
        ConfigEditorCore::ConfigDocument persisted;
        std::wstring error;
        require(persisted.Load(path.toStdWString(), error), "Cannot reload HDR gamma alias fixture");
        const std::string selectedSection = hdr->property("profileSection").toString().toStdString();
        const auto selectedSettings = persisted.SectionSettings(selectedSection);
        const auto canonical = std::find_if(selectedSettings.begin(), selectedSettings.end(), [](const auto& setting)
        { return setting.first == "hdr_tone_map_target_gamma"; });
        require(canonical != selectedSettings.end() && canonical->second == "2.6",
            (std::string("HDR target gamma did not save canonically in ") + selectedSection +
            "; current=" + persisted.Get(selectedSection.c_str(), "hdr_tone_map_target_gamma") +
            "; selected=" + hdr->currentData().toString().toStdString()).c_str());
        require(saved.contains("calibration_lut_input_gamma: 2.6"), "Ignored Color compatibility value was needlessly discarded");
    }
}

void testLegacyRendererColorSettingsMigrateToColorConfigs()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray configuration = readBytes(path);
    const qsizetype colorStart = configuration.indexOf(
        "[vprenderer.color.rec709]\n");
    const qsizetype viewportStart = configuration.indexOf(
        "[vprenderer.viewport]\n", colorStart);
    require(colorStart >= 0 && viewportStart > colorStart,
        "The Color Config fixture cannot be prepared for legacy migration");
    configuration.remove(colorStart, viewportStart - colorStart);
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
        file.write(configuration) == configuration.size(),
        "Cannot prepare a legacy Rendering color-settings fixture");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    QListWidget* colorProfiles = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.color.profiles"));
    require(colorProfiles->count() == 2,
        "Legacy Rendering color settings did not populate independent Color Config profiles");
    require(colorProfiles->item(0)->data(Qt::UserRole).toString() ==
            QStringLiteral("vprenderer.color.rec709") &&
        colorProfiles->item(1)->data(Qt::UserRole).toString() ==
            QStringLiteral("vprenderer.color.bt2020"),
        "Color Config migration did not preserve the legacy profile order");
    save(window);

    const QByteArray saved = readBytes(path);
    const qsizetype colorRec709Start = saved.indexOf(
        "[vprenderer.color.rec709]\n");
    const qsizetype colorRec709End = saved.indexOf("\n[", colorRec709Start + 1);
    const QByteArray rec709Color = saved.mid(colorRec709Start,
        colorRec709End - colorRec709Start);
    require(colorRec709Start >= 0 && colorRec709End > colorRec709Start &&
        saved.contains("[vprenderer.color.bt2020]\n") &&
        rec709Color.contains("when: ${key}==\"F5\"") &&
        !rec709Color.contains("sdr_target_nits:"),
        "Color Config migration incorrectly moved renderer nits into Color Config");
    const qsizetype rendererStart = saved.indexOf("[vprenderer.rec709]\n");
    const qsizetype rendererEnd = saved.indexOf("[vprenderer.bt2020]\n",
        rendererStart);
    const QByteArray renderer = saved.mid(rendererStart,
        rendererEnd - rendererStart);
    require(rendererStart >= 0 && rendererEnd > rendererStart &&
        renderer.contains("sdr_target_nits: 100") &&
        !renderer.contains("sdr_target_primaries:"),
        "Renderer nits did not remain in the Rendering profile");
}

void testLegacyVpInputOverrideMigratesToIndependentPolicySection()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QFile file(path);
    require(file.open(QIODevice::Append),
        "Could not append the legacy VP input override fixture");
    file.write("\n[vprenderer]\nvideo_conversion: NONE\n");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    QComboBox* conversion = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.input_processing.video_conversion"));
    require(conversion->currentData().toString() == QStringLiteral("NONE"),
        "The legacy VP input override was not loaded into the new selector");
    save(window);

    const QByteArray saved = readBytes(path);
    const int inputSection = saved.indexOf("[vprenderer.input_processing]");
    const int inputEnd = saved.indexOf(QByteArray("\n["), inputSection + 1);
    const QByteArray inputValues = inputSection >= 0 ? saved.mid(inputSection,
        inputEnd < 0 ? -1 : inputEnd - inputSection) : QByteArray();
    require(inputValues.contains("video_conversion: NONE"),
        "The migrated VP input override was not saved independently");
    require(!saved.contains("[vprenderer]\nvideo_conversion:"),
        "The legacy display-profile root still owns VP input processing");
    require(!saved.contains("[vprenderer.profile_1]"),
        "Migrating input policy created a synthetic display profile");
}

void testLldvNamedMetadataIsPreserved()
{
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create LLDV migration directory");
    const QString path = copyFixture(directory);
    QByteArray config = readBytes(path);
    config.replace("hdr_colorspace: FOLLOW_INPUT_LLDV", "hdr_colorspace: FOLLOW_INPUT");
    config.replace("hdr_luminance: FOLLOW_INPUT_LLDV", "hdr_luminance: FOLLOW_INPUT");
    config.replace("[lldv]", "[lldv.default]");
    config.replace("#max_cll: 1000", "max_cll: 1234");
    config.replace("#max_fall: 401", "max_fall: 432");
    config.replace("#mastering_min_luminance: 0.001",
        "mastering_min_luminance: 0.002");
    config.replace("#mastering_max_luminance: 4000",
        "mastering_max_luminance: 3500");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "Cannot write LLDV migration fixture");
    require(file.write(config) == config.size(),
        "Cannot replace LLDV migration fixture");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    require(window.findChild<QCheckBox*>(QStringLiteral("config.lldv.enabled")) == nullptr,
        "LLDV metadata handling is always enabled and must not be exposed as a toggle");
    require(requireControl<QLineEdit>(window,
        QStringLiteral("config.lldv.max_cll"))->text() == QStringLiteral("1234"),
        "Named LLDV profile did not retain MaxCLL");

    save(window);
    const QByteArray saved = readBytes(path);
    require(!saved.contains("[lldv]") && saved.contains("[lldv.default]"),
        "Named LLDV profile was unexpectedly renamed");
    require(saved.contains("hdr_colorspace: FOLLOW_INPUT_LLDV") &&
        saved.contains("hdr_luminance: FOLLOW_INPUT_LLDV"),
        "Explicit LLDV metadata remained silently disabled by FOLLOW_INPUT");
}

void testOptionalSectionsAreCreatedWhenEdited()
{
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create optional-section test directory");
    const QString path = copyFixture(directory);
    QByteArray config = readBytes(path);
    const auto removeSection = [&config](const QByteArray& section)
    {
        const int start = config.indexOf(section);
        require(start >= 0, "Optional-section fixture is missing a section");
        const int next = config.indexOf("\n[", start + section.size());
        config.remove(start, next < 0 ? config.size() - start : next - start + 1);
    };
    removeSection("[lldv]\n");
    removeSection("[logging]\n");
    removeSection("[shortcuts]\n");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "Cannot write optional-section fixture");
    require(file.write(config) == config.size(),
        "Cannot replace optional-section fixture");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    requireControl<QPushButton>(window, QStringLiteral("config.lldv.add_profile"))->click();
    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.max_cll"))
        ->setText(QStringLiteral("1200"));
    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.max_fall"))
        ->setText(QStringLiteral("400"));
    requireControl<QLineEdit>(window,
        QStringLiteral("config.lldv.mastering_min_luminance"))
        ->setText(QStringLiteral("0.002"));
    requireControl<QLineEdit>(window,
        QStringLiteral("config.lldv.mastering_max_luminance"))
        ->setText(QStringLiteral("3500"));
    requireControl<QCheckBox>(window, QStringLiteral("config.logging.debug"))
        ->setChecked(true);
    requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.fullscreen_toggle"))
        ->setText(QStringLiteral("Ctrl+Alt+F"));
    save(window);

    const QByteArray saved = readBytes(path);
    const int lldvStart = saved.toLower().indexOf("[lldv.new_1]\n");
    const int lldvEnd = saved.indexOf("\n[", lldvStart + 1);
    const QByteArray lldv = saved.mid(lldvStart,
        lldvEnd < 0 ? -1 : lldvEnd - lldvStart);
    require(lldvStart >= 0 && lldv.contains("max_cll: 1200") &&
        lldv.contains("max_fall: 400") &&
        lldv.contains("mastering_min_luminance: 0.002") &&
        lldv.contains("mastering_max_luminance: 3500"),
        "Editing LLDV metadata did not create and populate a named LLDV profile");
    require(saved.contains("[logging]\ndebug: true"),
        "Editing a logging control did not create the [logging] section");
    require(saved.contains("[shortcuts]\nfullscreen_toggle: Ctrl+Alt+F"),
        "Editing a shortcut did not create the [shortcuts] section");
}

void answerInputDialog(const QString& text)
{
    auto* timer = new QTimer(qApp);
    timer->setInterval(1);
    QObject::connect(timer, &QTimer::timeout, qApp, [timer, text]
    {
        for (QWidget* widget : QApplication::topLevelWidgets())
            if (auto* dialog = qobject_cast<QInputDialog*>(widget))
            {
                dialog->setTextValue(text);
                dialog->accept();
                timer->stop();
                timer->deleteLater();
                return;
            }
    });
    timer->start();
}

void answerMessageBox(int result)
{
    auto* timer = new QTimer(qApp);
    timer->setInterval(1);
    QObject::connect(timer, &QTimer::timeout, qApp, [timer, result]
    {
        for (QWidget* widget : QApplication::topLevelWidgets())
            if (auto* dialog = qobject_cast<QMessageBox*>(widget))
            {
                if (QAbstractButton* button = dialog->button(
                    static_cast<QMessageBox::StandardButton>(result)))
                    button->click();
                else
                    dialog->done(result);
                timer->stop();
                timer->deleteLater();
                return;
            }
    });
    timer->start();
}

void testIntegratedUpdatesRespectLocalPackage()
{
    QTemporaryDir directory;
    QWidget host; host.resize(1000, 700);
    UpdatePanel panel(directory.path(), &host, false);
    UpdatePanel unavailable(directory.path(), &host, false);
    unavailable.applyState(QJsonObject{{"error", "Automatic updates require a clean released package. Use a current setup or portable ZIP first."}});
    auto* unavailableIdentity = unavailable.findChild<QLabel*>("updates.identity");
    require(unavailableIdentity && unavailableIdentity->text() == "Installation status unavailable",
        "Initial helper error left installation identity reading indefinitely");
    require(unavailable.findChild<QLabel*>("updates.status")->text().contains("clean released package"),
        "Initial helper error did not explain the installation problem");
    bool retryAvailable = false;
    for (auto* button : unavailable.findChildren<QPushButton*>())
        if (button->text() == "Retry" && button->isEnabled()) retryAvailable = true;
    require(retryAvailable, "Initial installation error did not offer a retry");
    require(!panel.isWindow(), "Updates opened a separate top-level window");
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    auto* entry = window.findChild<QPushButton*>("config.openUpdates");
    require(entry, "Sidebar has no Updates entry"); window.show(); entry->click(); QApplication::processEvents();
    auto* pages = window.findChild<QStackedWidget*>("settingsPages");
    auto* embedded = window.findChild<QWidget*>("config.updates");
    require(embedded && pages && pages->currentWidget()->isAncestorOf(embedded) && !embedded->isWindow(),
        "Updates was not part of the Config settings page stack");
    require(window.findChild<QWidget*>("brandHeader")->isVisible() &&
        window.findChild<QWidget*>("sidebar")->isVisible(), "Updates hid the standard Config navigation");
    window.selectPage(0);
    require(!embedded->isVisible() && pages->currentIndex() == 0, "Settings navigation did not leave Updates");
    window.showUpdates();
    QJsonObject state{{"flavor", "config"}, {"version", "test"}, {"mode", "notify"}, {"channel", "beta"},
        {"status", "No update available"}, {"busy", false}, {"canDownload", false}, {"canInstall", false}};
    panel.applyState(state);
    auto* identity = panel.findChild<QLabel*>("updates.identity");
    require(identity && identity->text().contains("Config only"), "Config-only updates incorrectly require VP");
    auto* mode = panel.findChild<QComboBox*>("updates.mode");
    require(mode && mode->currentData() == "notify" && mode->isEnabled(), "Update mode did not reflect helper settings");
    static_cast<UpdatePanel*>(embedded)->applyState(state);
    const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!captures.isEmpty()) { QApplication::processEvents(); window.grab().save(QDir(captures).filePath("updates-settings.png")); }
    ConfigEditorWindow offline(directory.filePath(QStringLiteral("VideoProcessor.cfg")), 0, true, {}, {}, {}, 41686, {}, true);
    offline.showUpdates(); QApplication::processEvents();
    require(offline.findChild<QWidget*>("config.updates")->isVisible(), "Updates unavailable without a VP target");
    require(!offline.findChild<QPushButton*>("applyConfiguration")->isEnabled(), "Updates enabled offline configuration writes");

    state["flavor"] = "full"; state["busy"] = true; state["status"] = "Downloading"; panel.applyState(state);
    require(identity->text().contains("VideoProcessor and Config"), "Full package identity was not shown");
    require(!mode->isEnabled(), "Preferences remained mutable during installation operation");
    panel.applyState(QJsonObject{{"error", "Update helper unavailable"}});
    require(panel.findChild<QLabel*>("updates.status")->text().contains("unavailable"), "Helper error was not visible inside Config");
    panel.applyState(QJsonObject{{"error", "Timed out"}, {"connectionError", true}});
    require(panel.findChild<QLabel*>("updates.status")->text().contains("Reconnecting") &&
        !panel.findChild<QLabel*>("updates.status")->text().contains("setup"), "Disconnect incorrectly blamed setup");
    state["busy"] = false; panel.applyState(state);
    require(mode->isEnabled(), "Healthy helper response did not recover the page");

}

void testPersistentUpdatePanelBridge()
{
    const QString helperSource = qEnvironmentVariable("VP_UPDATE_HELPER_PATH");
    require(!helperSource.isEmpty() && QFileInfo::exists(helperSource),
        "Set VP_UPDATE_HELPER_PATH to a compiled updater to run the bridge integration test");
    QTemporaryDir directory;
    require(directory.isValid(), "Could not create an isolated updater root");
    const QString rootListPath = qEnvironmentVariable("VP_UPDATE_TEST_ROOT_LIST");
    if (!rootListPath.isEmpty())
    {
        QFile rootList(rootListPath);
        require(rootList.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text),
            "Could not record the isolated updater root for exact cache cleanup");
        rootList.write(directory.path().toUtf8()); rootList.write("\n");
    }
    const QString helper = directory.filePath(QStringLiteral("VideoProcessorUpdate.exe"));
    require(QFile::copy(helperSource, helper), "Could not copy the updater into the isolated root");
    QFile manifest(directory.filePath(QStringLiteral("INSTALL-MANIFEST.json")));
    require(manifest.open(QIODevice::WriteOnly), "Could not create the isolated install manifest");
    manifest.write("{\"schemaVersion\":1,\"applicationId\":\"VideoProcessor-42D852F1-70E9-43ED-8739-D61752106D59\",\"flavor\":\"full\",\"coreVersion\":\"panel-bridge-test\",\"rpcVersion\":2,\"configurationVersion\":1,\"files\":[]}");
    manifest.close();

    auto updaterProcessIds = [&]()
    {
        QSet<DWORD> processIds;
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return processIds;
        PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry))
        {
            do
            {
                HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
                if (!process) continue;
                wchar_t path[32768]{}; DWORD length = 32768;
                if (QueryFullProcessImageNameW(process, 0, path, &length) &&
                    QDir::cleanPath(QDir::fromNativeSeparators(QString::fromWCharArray(path, static_cast<int>(length))))
                        .compare(QDir::cleanPath(QDir::fromNativeSeparators(helper)), Qt::CaseInsensitive) == 0)
                    processIds.insert(entry.th32ProcessID);
                CloseHandle(process);
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
        return processIds;
    };
    auto countUpdaterProcesses = [&]() { return updaterProcessIds().size(); };
    auto waitFor = [&](const std::function<bool()>& predicate, int timeoutMs)
    {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < timeoutMs)
        {
            QApplication::processEvents(QEventLoop::AllEvents, 50);
            if (predicate()) return true;
            QThread::msleep(20);
        }
        QApplication::processEvents(QEventLoop::AllEvents, 50);
        return predicate();
    };

    // A rejected local manifest is terminal until the operator repairs it;
    // it must not leave a spinner or repeatedly spawn bridge processes.
    require(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate), "Could not mark test manifest dirty");
    manifest.write("{\"schemaVersion\":1,\"applicationId\":\"VideoProcessor-42D852F1-70E9-43ED-8739-D61752106D59\",\"flavor\":\"full\",\"coreVersion\":\"panel-bridge-test\",\"dirty\":true,\"files\":[]}");
    manifest.close();
    {
        UpdatePanel rejected(directory.path(), nullptr, true);
        rejected.show();
        auto* error = rejected.findChild<QLabel*>("updates.status");
        auto* identity = rejected.findChild<QLabel*>("updates.identity");
        require(waitFor([&] { return error && error->text().contains("clean released package"); }, 12000),
            "Dirty manifest did not report its actual installation error");
        require(identity && identity->text() == "Installation status unavailable", "Dirty manifest left a loading identity");
        require(waitFor([&] { return countUpdaterProcesses() == 0; }, 10000), "Rejected installation left updater processes running");
        QElapsedTimer stillRejected; stillRejected.start();
        while (stillRejected.elapsed() < 5000) {
            QApplication::processEvents(QEventLoop::AllEvents, 50);
            require(countUpdaterProcesses() == 0, "Rejected installation repeatedly restarted the updater");
            QThread::msleep(50);
        }
        require(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate), "Could not repair test manifest");
        manifest.write("{\"schemaVersion\":1,\"applicationId\":\"VideoProcessor-42D852F1-70E9-43ED-8739-D61752106D59\",\"flavor\":\"full\",\"coreVersion\":\"panel-bridge-test\",\"rpcVersion\":2,\"configurationVersion\":1,\"files\":[]}");
        manifest.close();
        QPushButton* retry = nullptr;
        for (auto* button : rejected.findChildren<QPushButton*>()) if (button->text() == "Retry") retry = button;
        require(retry && retry->isEnabled(), "Dirty manifest did not offer an enabled Retry button");
        retry->click();
        require(waitFor([&] { return identity->text().contains("panel-bridge-test"); }, 12000),
            "Retry did not reconnect after the manifest was repaired");
        rejected.hide();
        require(waitFor([&] { return countUpdaterProcesses() == 0; }, 10000), "Retry left updater processes running");
    }

    UpdatePanel panel(directory.path(), nullptr, true);
    auto* status = panel.findChild<QLabel*>("updates.status");
    require(status, "Update panel status label was not created");
    auto* mode = panel.findChild<QComboBox*>("updates.mode");
    require(mode, "Update mode control was not created");
    const int notifyIndex = mode->findData(QStringLiteral("notify"));
    const int manualIndex = mode->findData(QStringLiteral("manual"));
    require(notifyIndex >= 0 && manualIndex >= 0, "Manual or notify mode is missing from the mode selector");
    panel.show();
    // Queue two changes while the just-started persistent bridge is connecting.
    // Only the latest nondefault value should be saved.
    mode->setCurrentIndex(notifyIndex);
    mode->setCurrentIndex(manualIndex);
    if (!waitFor([&] { return status->text().contains(QStringLiteral("preferences saved"), Qt::CaseInsensitive) &&
        mode->currentData().toString() == QStringLiteral("manual"); }, 12000))
        throw std::runtime_error("Cold-start settings request was lost before the persistent bridge connected: status=" +
            status->text().toStdString() + "; mode=" + mode->currentData().toString().toStdString() +
            "; lastFrame=" + status->property("updaterLastFrame").toString().toStdString() +
            "; failure=" + status->property("updaterLastFailure").toString().toStdString() +
            "; lastSent=" + status->property("updaterLastSent").toString().toStdString() +
            "; lastSettings=" + status->property("updaterLastSettingsRequested").toString().toStdString() +
            "; lastPending=" + status->property("updaterLastPendingSettings").toString().toStdString() +
            "; timeoutState=" + status->property("updaterTimeoutState").toString().toStdString() +
            "; bytesToWrite=" + status->property("updaterBytesToWriteAfterSend").toString().toStdString() +
            "; bridge=" + status->property("updaterBridgeExit").toString().toStdString());

    QProcess stateProbe;
    stateProbe.start(helper, {"--root", directory.path(), "--control", "{\"command\":\"state\"}"});
    require(stateProbe.waitForFinished(10000), "Independent updater state probe timed out");
    const auto persisted = QJsonDocument::fromJson(stateProbe.readAllStandardOutput()).object();
    if (persisted.value("mode").toString() != QStringLiteral("manual"))
        throw std::runtime_error("Cold-start preference was not retained by the updater worker: " +
            QJsonDocument(persisted).toJson(QJsonDocument::Compact).toStdString());

    require(waitFor([&] { return countUpdaterProcesses() == 2; }, 6000),
        "Expected one updater worker and one persistent Config bridge process");
    const auto steadyProcesses = updaterProcessIds();
    require(steadyProcesses.size() == 2, "Could not identify the updater worker and Config bridge processes");
    QSet<DWORD> observedProcesses = steadyProcesses;
    QElapsedTimer pollingDuration; pollingDuration.start();
    while (pollingDuration.elapsed() < 7000)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        observedProcesses.unite(updaterProcessIds());
        QThread::msleep(20);
    }
    require(observedProcesses == steadyProcesses,
        "Repeated state polls launched extra helper processes instead of reusing one bridge");
    require(updaterProcessIds() == steadyProcesses,
        "The updater worker or Config bridge process changed during repeated state polls");

    panel.hide();
    require(waitFor([&] { return countUpdaterProcesses() == 0; }, 10000),
        "Hiding Config did not detach and release its idle updater worker");
    panel.show();
    require(waitFor([&] { return countUpdaterProcesses() == 2; }, 12000),
        "Reopening Config did not reconnect to a fresh worker and bridge");
    panel.hide();
    require(waitFor([&] { return countUpdaterProcesses() == 0; }, 10000),
        "Second Config close left an idle updater process behind");
}

void testUpdateShutdownDiscardsEditsWithoutPrompt()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    const QByteArray original = readBytes(path);
    const UINT message = RegisterWindowMessageW(L"VideoProcessor.UpdateExit.v1");
    require(message != 0, "Cannot register updater shutdown request");
    for (bool dirty : { false, true })
    {
        ConfigEditorWindow window(path, 0, true);
        if (dirty)
        {
            auto* field = requireControl<QCheckBox>(window, "config.general.fullscreen");
            field->setChecked(!field->isChecked());
        }
        const HWND handle = reinterpret_cast<HWND>(window.winId());
        window.hide();
        bool prompted = false;
        QTimer dismissUnexpectedPrompt;
        QObject::connect(&dismissUnexpectedPrompt, &QTimer::timeout, [&prompted]
        {
            for (QWidget* widget : QApplication::topLevelWidgets())
                if (auto* dialog = qobject_cast<QMessageBox*>(widget))
                {
                    prompted = true;
                    dialog->done(QMessageBox::Cancel);
                }
        });
        dismissUnexpectedPrompt.start(10);
        for (int attempt = 0; attempt < 2; ++attempt)
            require(SendMessageW(handle, message, 0, 0) == 1,
                "Updater shutdown was not acknowledged");
        require(!prompted, "Updater shutdown prompted about unsaved edits");
        require(window.isHidden(), "Updater shutdown revealed hidden Config");
        require(readBytes(path) == original, "Updater shutdown saved unsaved edits");
        require(SendMessageW(handle, message, 1, 0) == 3,
            "Hidden Config did not report tray-only restart state");
        // Destroy the fixture before its queued application quit.
    }
}

void testDvModeSelectorPreservesLldvSettings()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray original = readBytes(path);
    original.replace("[lldv]", "[lldv.cinema]\ndolby_vision_tunnel: false");
    original.replace("#max_cll: 1000", "max_cll: 1234");
    original.replace("#max_fall: 401", "max_fall: 432");
    original.replace("fullscreen_monitor_name:", "#fullscreen_monitor_name:");
    original += "\n[lldv.streaming]\ndolby_vision_tunnel: true\n";
    QFile fixture(path);
    require(fixture.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "Cannot prepare per-profile DV fixture");
    require(fixture.write(original) == original.size(), "Cannot write DV mode fixture");
    fixture.close();
    ConfigEditorWindow window(path, 0, true);
    window.resize(1180, 1000);
    window.selectPage(5);
    window.show();
    QApplication::processEvents();
    auto* list = requireControl<QListWidget>(window, "config.lldv.profiles");
    auto* tunneling = requireControl<QRadioButton>(window, "config.dv.mode.tunneling");
    auto* lldv = requireControl<QRadioButton>(window, "config.dv.mode.lldv");
    auto* metadata = requireControl<QWidget>(window, "config.dv.lldv_settings");
    require(list->count() == 2 && lldv->isChecked() && metadata->isVisible(),
        "Cinema must open in LLDV mode with its existing fields");
    bool dvNavigation = false;
    for (auto* button : window.findChildren<QPushButton*>())
        if (button->text() == QStringLiteral("DV") && button->isChecked())
            dvNavigation = true;
    require(dvNavigation, "The navigation entry was not renamed to DV");
    const auto capture = [&window](const QString& name)
    {
        const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
        if (captures.isEmpty()) return;
        QDir().mkpath(captures);
        QApplication::processEvents();
        require(window.grab().save(QDir(captures).filePath(name)),
            "Cannot capture per-profile DV preview");
    };
    save(window);
    capture("dv-lldv-preview.png");
    list->setCurrentRow(1);
    require(tunneling->isChecked() && !lldv->isChecked() && !metadata->isVisible(),
        "Streaming did not load its own DV Tunneling mode");
    require(list->isVisible(), "DV Tunneling hid the profile list");
    capture("dv-tunneling-preview.png");

    // Change Streaming only, then verify Cinema still owns its original mode.
    lldv->click();
    list->setCurrentRow(0);
    require(lldv->isChecked() && metadata->isVisible(),
        "Changing Streaming changed Cinema's mode");
    require(requireControl<QLineEdit>(window, "config.lldv.max_cll")->text() == "1234",
        "Changing another profile lost Cinema metadata");
    tunneling->click();
    list->setCurrentRow(1);
    require(lldv->isChecked() && metadata->isVisible(),
        "Changing Cinema changed Streaming's mode");
    save(window);

    ConfigFile config;
    require(config.Load(path.toStdString()), "Cannot load saved DV profiles");
    RendererProfileConfig::Model model;
    std::string error;
    require(RendererProfileConfig::Read(config, model, error), error.c_str());
    require(model.profiles.at("lldv.cinema").settings.at("dolby_vision_tunnel") == "true" &&
        model.profiles.at("lldv.streaming").settings.at("dolby_vision_tunnel") == "false",
        "Profile modes were not saved independently");
    RendererProfileConfig::ResolvedLldv cinemaMode;
    RendererProfileConfig::ResolvedLldv streamingMode;
    require(RendererProfileConfig::ResolveLldv(model, "cinema", cinemaMode, error), error.c_str());
    require(RendererProfileConfig::ResolveLldv(model, "streaming", streamingMode, error), error.c_str());
    require(cinemaMode.UseDolbyVisionTunnel(false) && !streamingMode.UseDolbyVisionTunnel(true),
        "Saved profile selections did not resolve to their runtime modes");
    const QByteArray saved = readBytes(path);
    require(saved.contains("max_cll: 1234") && saved.contains("max_fall: 432") &&
        saved.contains("#mastering_max_luminance: 4000"),
        "Changing profile modes lost LLDV metadata or comments");
    ConfigEditorWindow reopened(path, 0, true);
    auto* reopenedList = requireControl<QListWidget>(reopened, "config.lldv.profiles");
    require(requireControl<QRadioButton>(reopened, "config.dv.mode.tunneling")->isChecked(),
        "Cinema's saved DV Tunneling mode was not restored");
    reopenedList->setCurrentRow(1);
    require(requireControl<QRadioButton>(reopened, "config.dv.mode.lldv")->isChecked(),
        "Streaming's saved LLDV mode was not restored");
}
void testLldvStandardProfiles()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray original = readBytes(path);
    original.replace("#max_cll: 1000", "max_cll: 1234");
    QFile fixture(path);
    require(fixture.open(QIODevice::WriteOnly | QIODevice::Truncate), "Cannot update LLDV fixture");
    require(fixture.write(original) == original.size(), "Cannot write LLDV singleton metadata");
    fixture.close();
    ConfigEditorWindow window(path, 0, true);
    auto* list = requireControl<QListWidget>(window, QStringLiteral("config.lldv.profiles"));
    require(list->count() == 1, "Singleton migration must produce exactly one LLDV profile");
    require(list->item(0)->data(Qt::UserRole).toString() == QStringLiteral("lldv.profile_1"),
        "Singleton was not migrated to a standard named profile");
    require(readBytes(path) == original, "Migration changed disk before saving");
    auto* cll = requireControl<QLineEdit>(window, QStringLiteral("config.lldv.max_cll"));
    require(cll->text() == QStringLiteral("1234"), "Singleton migration changed existing metadata");
    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.max_fall"))->setText(QStringLiteral("432"));
    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.mastering_min_luminance"))->setText(QStringLiteral("0.002"));
    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.mastering_max_luminance"))->setText(QStringLiteral("3500"));
    requireControl<QPushButton>(window, QStringLiteral("config.lldv.add_profile"))->click();
    require(list->count() == 2, "Cannot add an LLDV profile");
    cll->setText(QStringLiteral("2000"));
    auto* name = requireControl<QLineEdit>(window, QStringLiteral("config.lldv.name"));
    name->setText(QStringLiteral("Cinema"));
    QMetaObject::invokeMethod(name, "editingFinished", Qt::DirectConnection);
    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.shortcut"))->setText(QStringLiteral("Ctrl+Alt+L"));
    requireControl<QLineEdit>(window, QStringLiteral("config.lldv.cycle_shortcut"))->setText(QStringLiteral("Ctrl+Shift+L"));
    requireControl<QCheckBox>(window, QStringLiteral("config.lldv.use_rule"))->setChecked(true);
    requireControl<QPlainTextEdit>(window, QStringLiteral("config.lldv.when"))->setPlainText(QStringLiteral("${eotf} == \"HDR\""));
    requireControl<QPushButton>(window, QStringLiteral("config.lldv.move_up"))->click();
    require(list->currentRow() == 0, "LLDV reorder failed");
    list->setCurrentRow(1);
    require(cll->text() == QStringLiteral("1234"), "LLDV profiles share edited values");
    save(window);
    const QByteArray saved = readBytes(path).toLower();
    require(!saved.contains("[lldv]"), "Saved LLDV configuration still uses the singleton");
    require(saved.indexOf("[lldv.cinema]") < saved.indexOf("[lldv.profile_1]"),
        "LLDV profile order did not persist");
    require(saved.contains("#mastering_max_luminance: 4000"), "LLDV migration lost comments");
    ConfigFile config;
    require(config.Load(path.toStdString()), "Cannot load saved LLDV profiles");
    RendererProfileConfig::Model model;
    RendererProfileConfig::ResolvedLldv resolved;
    std::string error;
    require(RendererProfileConfig::Read(config, model, error), error.c_str());
    require(RendererProfileConfig::ResolveLldv(model, "cinema", resolved, error), error.c_str());
    require(resolved.hasMaxCll && resolved.maxCll == 2000, "Runtime did not resolve Cinema metadata");
    require(RendererProfileConfig::ResolveLldv(model, "profile_1", resolved, error), error.c_str());
    require(resolved.maxCll == 1234 && resolved.maxFall == 432 &&
        resolved.masteringMinLuminance == 0.002 && resolved.masteringMaxLuminance == 3500,
        "Runtime did not resolve migrated metadata");
    ConfigEditorWindow reopened(path, 0, true);
    require(requireControl<QLineEdit>(reopened, QStringLiteral("config.lldv.cycle_shortcut"))->text() == QStringLiteral("Ctrl+Shift+L"),
        "LLDV cycle shortcut did not persist");
    require(requireControl<QPlainTextEdit>(reopened, QStringLiteral("config.lldv.when"))->toPlainText() == QStringLiteral("${eotf} == \"HDR\""),
        "LLDV rule did not persist");
    auto* reopenedList = requireControl<QListWidget>(reopened, QStringLiteral("config.lldv.profiles"));
    require(reopenedList->count() == 2, "Named LLDV profiles did not survive reopening");
    require(requireControl<QLineEdit>(reopened, QStringLiteral("config.lldv.max_cll"))->text() == QStringLiteral("2000"),
        "First LLDV profile did not retain its own metadata");
    reopenedList->setCurrentRow(1);
    require(requireControl<QLineEdit>(reopened, QStringLiteral("config.lldv.mastering_max_luminance"))->text() == QStringLiteral("3500"),
        "Migrated LLDV metadata did not survive reopening");
    answerMessageBox(QMessageBox::Yes);
    requireControl<QPushButton>(reopened, QStringLiteral("config.lldv.remove_profile"))->click();
    require(reopenedList->count() == 1, "Cannot remove an LLDV profile");
    save(reopened);
}
void testProfileLabelsSurviveRenameAndReopen()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot write profile name fixture");
    file.write("[general]\nrenderer: VP Renderer\n"
        "[vprenderer.Standard]\n"
        "[vprenderer.motion.profile_1]\nlabel: Default\nsmooth_motion: auto\n"
        "[vprenderer.motion.profile_off]\nlabel: Smooth Motion Off\nsmooth_motion: off\n"
        "[vprenderer.scaling.TV]\nupscaler: bicubic\n");
    file.close();
    const QString renderLabel = QStringLiteral("\u2605 #1 [4K] ; film_A / 2.35:1]");
    const auto selectOff = [](ConfigEditorWindow& editor) {
        auto* list = requireControl<QListWidget>(editor, "config.vprenderer.motion.profiles");
        require(list->count() == 2, "Unexpected motion list");
        list->setCurrentRow(1);
    };
    const auto rename = [](ConfigEditorWindow& editor, const QString& field, const QString& label) {
        auto* name = requireControl<QLineEdit>(editor, field);
        name->setText(label);
        QMetaObject::invokeMethod(name, "editingFinished", Qt::DirectConnection);
        require(name->text() == label, "Profile editor changed the typed name");
    };
    ConfigEditorWindow window(path, 0, true);
    selectOff(window);
    rename(window, "config.vprenderer.motion.name", "Off");
    rename(window, "config.vprenderer.name", renderLabel);
    rename(window, "config.vprenderer.scaling.name", "24p TV");
    save(window);
    const auto bytes = readBytes(path);
    require(bytes.contains("[vprenderer.motion.profile_off]") && bytes.contains("label: Off") &&
        bytes.contains("label: Default") && bytes.contains("smooth_motion: off") &&
        bytes.contains("smooth_motion: auto"), "Motion rename modified its selection ID or mode");
    ConfigEditorWindow reopened(path, 0, true);
    selectOff(reopened);
    require(requireControl<QLineEdit>(reopened, "config.vprenderer.motion.name")->text() == "Off" &&
        requireControl<QLineEdit>(reopened, "config.vprenderer.name")->text() == renderLabel &&
        requireControl<QLineEdit>(reopened, "config.vprenderer.scaling.name")->text() == "24p TV",
        "Profile name lost on Apply and reopen");
}

void testProfileLifecycleThroughWidgets()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    QListWidget* list = requireControl<QListWidget>(window,
        QStringLiteral("config.queue.profiles"));
    require(list->count() == 2, "Queue profiles did not load");

    list->setCurrentRow(1);
    QLineEdit* name = requireControl<QLineEdit>(window,
        QStringLiteral("config.queue.name"));
    name->setText(QStringLiteral("Cinema Queue"));
    QMetaObject::invokeMethod(name, "editingFinished", Qt::DirectConnection);
    require(list->currentItem()->text().startsWith(QStringLiteral("Cinema Queue")),
        "Profile rename did not update the list");

    requireControl<QPushButton>(window, QStringLiteral("config.queue.move_up"))->click();
    require(list->currentRow() == 0, "Move up did not reorder the profile");
    require(list->item(0)->text().contains(QStringLiteral("Default")),
        "First reordered profile was not marked default");

    const int beforeAdd = list->count();
    requireControl<QPushButton>(window, QStringLiteral("config.queue.add_profile"))->click();
    require(list->count() == beforeAdd + 1, "Add profile did not create a profile");
    require(list->currentItem()->text().startsWith(QStringLiteral("New 1")),
        "Add profile did not select the first available generated name");
    require(name->text() == QStringLiteral("New 1"),
        "A generated profile name was not loaded into Profile details");
    name->clear();
    answerMessageBox(QMessageBox::Ok);
    QMetaObject::invokeMethod(name, "editingFinished", Qt::DirectConnection);
    require(name->text() == QStringLiteral("New 1"),
        "Rejecting an empty profile name left the editor blank");
    QCoreApplication::processEvents();

    requireControl<QPushButton>(window, QStringLiteral("config.queue.add_profile"))->click();
    require(list->count() == beforeAdd + 2 &&
        list->currentItem()->text().startsWith(QStringLiteral("New 2")),
        "Add profile did not skip an existing generated name");
    answerMessageBox(QMessageBox::Yes);
    requireControl<QPushButton>(window, QStringLiteral("config.queue.remove_profile"))->click();
    for (int row = 0; row < list->count(); ++row)
        if (list->item(row)->text().startsWith(QStringLiteral("New 1")))
        {
            list->setCurrentRow(row);
            break;
        }
    answerMessageBox(QMessageBox::Yes);
    requireControl<QPushButton>(window, QStringLiteral("config.queue.remove_profile"))->click();
    require(list->count() == beforeAdd, "Remove profile did not remove the selected profile");
    save(window);
    const QByteArray saved = readBytes(path);
    const QByteArray lowerSaved = saved.toLower();
    require(lowerSaved.contains("[queue.cinema_queue]"), "Renamed profile header was not saved");
    require(lowerSaved.indexOf("[queue.cinema_queue]") < lowerSaved.indexOf("[queue.profile_1]"),
        "Reordered profile file order was not saved");
    require(!lowerSaved.contains("new_1"), "Removed profile was serialized");
}

void testUnrelatedContentRemainsExact()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray original = readBytes(path);
    original.replace("max_core_count: 2\n", "max_core_count: 1\nchroma_downsampling: LEGACY\n");
    {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "Cannot prepare manual conversion settings");
        file.write(original);
    }
    const QList<QByteArray> preservedBlocks = {
        "[directshow.conversion]\nconversion_method: SIMD\nmin_core_count: 1\nmax_core_count: 1\nchroma_downsampling: LEGACY",
        "[directshow.ppm]\nppm: auto",
        "# These audio scripts deliberately keep their millisecond delay arguments literal.",
        "# Disabled after VP-0095 topology-mode regression; retained for later retest: fullscreen_monitor_session_mode: target-only"
    };
    for (const QByteArray& block : preservedBlocks)
        require(original.contains(block), "Preservation marker missing from source fixture");

    ConfigEditorWindow window(path, 0, true);
    requireControl<QCheckBox>(window, QStringLiteral("config.general.scene_detect"))->setChecked(false);
    save(window);
    const QByteArray saved = readBytes(path);
    for (const QByteArray& block : preservedBlocks)
        require(saved.contains(block), "An unrelated manual block changed during UI save");
    QByteArray advanced = saved;
    advanced.replace("chroma_downsampling: LEGACY", "chroma_downsampling: ADVANCED");
    {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "Cannot prepare ADVANCED settings");
        file.write(advanced);
    }
    ConfigEditorWindow advancedWindow(path, 0, true);
    requireControl<QCheckBox>(advancedWindow, QStringLiteral("config.general.scene_detect"))->setChecked(true);
    save(advancedWindow);
    require(readBytes(path).contains("chroma_downsampling: ADVANCED"), "UI save changed ADVANCED");
    require(advancedWindow.findChild<QWidget*>(QStringLiteral("config.directshow.conversion.chroma_downsampling")) == nullptr,
        "Manual chroma policy leaked into UI");
}

void testSceneDetectionDefaultsOffAndHidesManualOverrides()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray configuration = readBytes(path);
    configuration.replace("scene_detect: true\n", "");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "Cannot prepare the scene detection fixture");
    file.write(configuration);
    file.close();

    ConfigEditorWindow window(path, 0, true);
    QCheckBox* sceneDetection = requireControl<QCheckBox>(window,
        QStringLiteral("config.general.scene_detect"));
    require(!sceneDetection->isChecked(),
        "Scene detection should be off when it is absent from configuration");
    require(window.findChild<QCheckBox*>(QStringLiteral(
        "config.general.disable_detection_features")) == nullptr,
        "Manual detection-feature override leaked into the editor UI");
    require(window.findChild<QCheckBox*>(QStringLiteral(
        "config.general.scene_correction_basic")) == nullptr,
        "Basic scene correction leaked into the editor UI");

    sceneDetection->setChecked(true);
    save(window);
    require(readBytes(path).contains("scene_detect: true"),
        "Enabling scene detection did not persist its configured value");
    ConfigEditorWindow reopened(path, 0, true);
    auto* enabled = requireControl<QCheckBox>(reopened, QStringLiteral("config.general.scene_detect"));
    require(enabled->isChecked() && enabled->toolTip().contains(QStringLiteral("experimental")),
        "The existing checkbox should identify and reload experimental scene correction");
    const auto help = enabled->toolTip();
    require(help.contains(QStringLiteral("matching input and display rates")) &&
        help.contains(QStringLiteral("Smooth Motion off or bypassed")) &&
        help.contains(QStringLiteral("presentation queue depth 3")),
        "Scene correction should explain matched playback at any supported rate");
    require(help.contains(QStringLiteral("linear Smooth Motion")) &&
        help.contains(QStringLiteral("23.976/24 fps to 59.94/60 Hz")) &&
        help.contains(QStringLiteral("Independent Flip")) &&
        help.contains(QStringLiteral("one generated refresh")),
        "Scene correction should distinguish Smooth Motion hold recovery from dropping a source frame");
    enabled->setChecked(false);
    save(reopened);
    require(readBytes(path).contains("scene_detect: false"), "Disabling scene correction was not persisted");
}

void testVirtualShaderOffOptionPersistsWhenConfigured()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray configuration = readBytes(path);
    const qsizetype rootStart = configuration.indexOf("[shader.nls]\n");
    const qsizetype nextSection = configuration.indexOf("\n[shader.nls.", rootStart);
    require(rootStart >= 0 && nextSection > rootStart,
        "Shader root section was not found in the fixture");
    configuration.remove(rootStart, nextSection - rootStart + 1);
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "Cannot prepare shader fixture without a default profile section");
    require(file.write(configuration) == configuration.size(),
        "Cannot write shader fixture without a default profile section");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    QListWidget* modes = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.nls.modes"));
    require(modes->count() >= 1 &&
        modes->item(0)->data(Qt::UserRole).toString().compare(
            QStringLiteral("shader.nls"), Qt::CaseInsensitive) != 0,
        "The editor synthesized a fixed Default profile without a root section");
    modes->setCurrentRow(0);
    const QString selectedSection = modes->currentItem()->data(Qt::UserRole).toString();
    QLineEdit* shortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.nls.shortcut"));
    shortcut->setText(QStringLiteral("Ctrl+0"));
    save(window);
    const QByteArray saved = readBytes(path);
    require(!saved.contains("[shader.nls]\n"),
        "Editing the first named profile recreated the removed fixed root");
    const QByteArray header = "[" + selectedSection.toLocal8Bit() + "]";
    const qsizetype selectedStart = saved.indexOf(header);
    const qsizetype selectedEnd = saved.indexOf("\n[", selectedStart + 1);
    const QByteArray selected = saved.mid(selectedStart,
        selectedEnd < 0 ? -1 : selectedEnd - selectedStart);
    require(selected.contains("shortcut: Ctrl+0"),
        "Editing the first named profile did not persist its shortcut");
}

void testShaderProfileListsCanReturnToEmptyWithoutSyntheticRoots()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray configuration = readBytes(path);
    QList<QByteArray> retained;
    bool skip = false;
    for (const QByteArray& line : configuration.split('\n'))
    {
        const QByteArray trimmed = line.trimmed();
        if (trimmed.startsWith('['))
            skip = trimmed.startsWith("[shader.nls") ||
                trimmed.startsWith("[shader.standard");
        if (!skip) retained.push_back(line);
    }
    configuration = retained.join('\n');
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
        file.write(configuration) == configuration.size(),
        "Cannot create an empty shader-profile fixture");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    QListWidget* nls = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.nls.modes"));
    QListWidget* standard = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.standard.items"));
    require(nls->count() == 0 && standard->count() == 0,
        "An empty shader family synthesized a profile row");

    requireControl<QPushButton>(window,
        QStringLiteral("config.shader.nls.add"))->click();
    require(nls->count() == 1 && nls->currentItem(),
        "NLS could not create its first ordinary profile");
    requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.nls.label"))->setText(
            QStringLiteral("Off"));
    require(nls->currentItem()->text() == QStringLiteral("Off"),
        "First NLS profile did not use its configured name");
    answerMessageBox(QMessageBox::Yes);
    requireControl<QPushButton>(window,
        QStringLiteral("config.shader.nls.remove"))->click();
    require(nls->count() == 0,
        "NLS could not remove its final configured profile");

    requireControl<QPushButton>(window,
        QStringLiteral("config.shader.standard.add"))->click();
    require(standard->count() == 1 && standard->currentItem(),
        "Standard could not create its first ordinary profile");
    requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.standard.label"))->setText(
            QStringLiteral("Off"));
    require(standard->currentItem()->text() == QStringLiteral("Off"),
        "First Standard profile did not use its configured name");
    answerMessageBox(QMessageBox::Yes);
    requireControl<QPushButton>(window,
        QStringLiteral("config.shader.standard.remove"))->click();
    require(standard->count() == 0,
        "Standard could not remove its final configured profile");

    save(window);
    const QByteArray saved = readBytes(path);
    require(!saved.contains("[shader.nls") &&
        !saved.contains("[shader.standard"),
        "Saving empty shader lists recreated a synthetic root section");
    ConfigEditorWindow reloaded(path, 0, true);
    require(requireControl<QListWidget>(reloaded,
        QStringLiteral("config.shader.nls.modes"))->count() == 0 &&
        requireControl<QListWidget>(reloaded,
            QStringLiteral("config.shader.standard.items"))->count() == 0,
        "Empty shader lists did not survive save and reload");
}

void testDisablingShaderRulePreservesShortcut()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    QListWidget* modes = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.nls.modes"));
    require(modes->count() > 1, "NLS fixture did not load");
    modes->setCurrentRow(1);

    QLineEdit* shortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.nls.shortcut"));
    QCheckBox* useRule = requireControl<QCheckBox>(window,
        QStringLiteral("config.shader.nls.use_rule"));
    QPlainTextEdit* rule = requireControl<QPlainTextEdit>(window,
        QStringLiteral("config.shader.nls.when"));
    shortcut->setText(QStringLiteral("Shift+N"));
    rule->setPlainText(QStringLiteral("${eotf} == \"HDR\""));
    require(useRule->isChecked(), "Entering a shader rule did not enable it");
    useRule->setChecked(false);
    save(window);

    const QByteArray saved = readBytes(path);
    const qsizetype start = saved.indexOf("[shader.nls.standard]");
    const qsizetype end = saved.indexOf("[shader.nls.protected]", start);
    require(start >= 0 && end > start, "Shader mode sections were not saved");
    const QByteArray standard = saved.mid(start, end - start);
    require(standard.contains("shortcut: Shift+N"),
        "Disabling a shader rule removed its manual shortcut");
    require(!standard.contains("when:"),
        "Disabling a shader rule did not remove only its when expression");
}

void testRendererProfileSectionsCollapseAndPersist()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.selectPage(2);
    window.show();
    QCoreApplication::processEvents();

    QToolButton* toneMapping = requireControl<QToolButton>(window,
        QStringLiteral("rendererSection.toneMapping"));
	QToolButton* lut = requireControl<QToolButton>(window,
		QStringLiteral("rendererSection.calibration"));
    QStackedWidget* pages = requireControl<QStackedWidget>(window,
        QStringLiteral("settingsPages"));
	require(!toneMapping->isChecked() &&
		lut->isChecked(),
        "A renderer section was not collapsed initially");
    QWidget* toneMappingContent = requireControl<QWidget>(window,
        QStringLiteral("rendererSection.toneMapping.content"));
    require(toneMappingContent->findChild<QLineEdit*>(
        QStringLiteral("config.vprenderer.sdr_target_nits")) != nullptr &&
        toneMappingContent->findChild<QLineEdit*>(
            QStringLiteral("config.vprenderer.sdr_black_nits")) != nullptr,
        "Renderer luminance controls are not grouped under Tone mapping");
    require(pages->widget(2)->findChild<QToolButton*>(
        QStringLiteral("rendererSection.calibration")) == nullptr &&
        pages->widget(2)->findChild<QToolButton*>(
            QStringLiteral("rendererSection.sourceColor")) == nullptr,
        "Display calibration or Source transfer is still shown in Rendering");
    window.selectPage(16);
    QToolButton* calibration = requireControl<QToolButton>(window,
        QStringLiteral("rendererSection.calibration"));
    QToolButton* sourceColor = calibration;
    QWidget* calibrationContent = requireControl<QWidget>(window,
        QStringLiteral("rendererSection.calibration.content"));
    require(calibration->isChecked() && sourceColor->isChecked(),
        "Display calibration and SDR gamma processing should initially be expanded");
    require(sourceColor->text() == QStringLiteral("Display calibration"),
        "The SDR input-transfer controls are not grouped under Color Config Source transfer");
    require(calibrationContent->findChild<QLineEdit*>(
        QStringLiteral("config.vprenderer.color.sdr_target_nits")) == nullptr &&
        pages->widget(16)->findChild<QLineEdit*>(
            QStringLiteral("config.vprenderer.color.sdr_black_nits")) == nullptr,
        "Color Config incorrectly exposes renderer white/black nits");
    require(window.findChild<QComboBox*>(
        QStringLiteral("config.vprenderer.default_screen_profile")) == nullptr,
        "The obsolete legacy screen-profile selector is still exposed");
    require(window.findChild<QComboBox*>(
        QStringLiteral("config.vprenderer.deband")) == nullptr,
        "The overlapping legacy debanding toggle is still exposed");
    require(pages->widget(2)->findChild<QToolButton*>(
        QStringLiteral("rendererSection.outputExperiments")) == nullptr,
        "Output experiments are still owned by Rendering");
    window.selectPage(13);
    QToolButton* outputExperiments = requireControl<QToolButton>(window,
        QStringLiteral("rendererSection.outputExperiments"));
    require(!outputExperiments->isChecked(),
        "Output experiments were expanded initially");
    QToolButton* advancedOutput = requireControl<QToolButton>(window,
        QStringLiteral("rendererSection.advancedOutput"));
    require(advancedOutput->isChecked(),
        "Output transport should be discoverable initially");
    QCheckBox* vpOwnedPresenter = requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_vp_owned_dxgi_presenter"));
    require(requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.output_diagnostics")) &&
        requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_disable_shader_cache")) &&
        requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_disable_compute")) &&
        requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_force_8bit_sdr_swapchain")) &&
        vpOwnedPresenter &&
        requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_allow_limited_g22")),
        "Output experiment controls are missing from the editor");
    require(vpOwnedPresenter->accessibleName() ==
        QStringLiteral("Force VP-owned DXGI presenter (flip only, beta)"),
        "The VP-owned DXGI beta path is not labelled as a flip-only diagnostic");
    require(requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.report_bt2020_to_display")),
        "The Color Config display-reporting control is not included in Display calibration");
    require(requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_gamma")),
        "The Color Config display-transfer control is not included in Display calibration");
    require(requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_presentation")) &&
        requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_range")) &&
        requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_transport_gamma")),
        "The ordinary output controls are not included in Advanced output");
    QComboBox* upscaler = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.scaling.upscaler"));
    QComboBox* downscaler = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.scaling.downscaler"));
    for (const QString& value : { QStringLiteral("none"),
        QStringLiteral("nearest"), QStringLiteral("oversample"),
        QStringLiteral("gaussian"), QStringLiteral("catmull_rom"),
        QStringLiteral("lanczos"), QStringLiteral("ewa_lanczos4sharpest") })
        require(upscaler->findData(value) >= 0,
            "The upscaler selector is missing a supported libplacebo filter");
    for (const QString& value : { QStringLiteral("box"),
        QStringLiteral("hermite"),
        QStringLiteral("gaussian"), QStringLiteral("catmull_rom"),
        QStringLiteral("mitchell"), QStringLiteral("lanczos") })
        require(downscaler->findData(value) >= 0,
            "The downscaler selector is missing a supported libplacebo filter");
    require(downscaler->findData(QStringLiteral("none")) < 0 &&
        downscaler->findData(QStringLiteral("ewa_lanczos")) < 0,
        "Downscaler choices include a retired mode");
    QComboBox* refreshRateSwitch = pages->widget(22)->findChild<QComboBox*>(
        QStringLiteral("config.general.switch_refresh_rate"));
    require(refreshRateSwitch != nullptr &&
        pages->widget(0)->findChild<QComboBox*>(
            QStringLiteral("config.general.switch_refresh_rate")) == nullptr &&
        refreshRateSwitch->itemData(0).toString() == QStringLiteral("never") &&
        refreshRateSwitch->itemText(0) == QStringLiteral("Never") &&
        refreshRateSwitch->itemData(1).toString() == QStringLiteral("fullscreen_only") &&
        refreshRateSwitch->itemText(1) == QStringLiteral("Full Screen Only") &&
        refreshRateSwitch->itemData(2).toString() == QStringLiteral("always") &&
        refreshRateSwitch->itemText(2) == QStringLiteral("Always") &&
        pages->widget(2)->findChild<QComboBox*>(
        QStringLiteral("config.general.switch_refresh_rate")) == nullptr,
        "Switch refresh rate selector was not moved to the top-level Display page");
    QComboBox* debanding = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.scaling.deband_strength"));
    QComboBox* displayBitDepth = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.scaling.display_bit_depth"));

    require(window.findChild<QWidget*>(QStringLiteral("rendererSection.externalHdrLut.content")) == nullptr,
        "Separate LUT section remains after calibration grouping");
    require(calibrationContent->isVisibleTo(&window),
        "Display calibration content is visible while collapsed");

    window.selectPage(16);
    sourceColor->click();
    require(!sourceColor->isChecked(), "SDR gamma processing did not collapse");
    sourceColor->click();
    require(sourceColor->isChecked() && requireControl<QWidget>(window,
        QStringLiteral("rendererSection.calibration.content"))->isVisibleTo(&window),
        "Source transfer section did not expand");
    QListWidget* colorProfiles = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.color.profiles"));
    if (colorProfiles->count() > 1) colorProfiles->setCurrentRow(1);
    QCoreApplication::processEvents();
    require(sourceColor->isChecked(),
        "Renderer section expansion state changed when selecting another profile");
    // Selecting the canonical control must retire the compatibility toggle,
    // so saving cannot leave two conflicting debanding values in one profile.
    window.selectPage(17);
    QListWidget* scalingProfiles = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.scaling.profiles"));
    scalingProfiles->setCurrentRow(0);
    QCoreApplication::processEvents();
    selectData(debanding, QStringLiteral("light"));
    selectData(displayBitDepth, QStringLiteral("8"));
    selectData(downscaler, QStringLiteral("gpu"));
    save(window);
    const QByteArray saved = readBytes(path);
    require(saved.contains("deband_strength: light") &&
        !saved.contains("\ndeband:") &&
        saved.contains("display_bit_depth: 8") &&
        saved.contains("downscaler: gpu"),
        "Renderer processing controls did not persist canonically");
}

void testOutputExperimentsPersistAndRestoreDefaults()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.selectPage(13);
    window.show();
    QCoreApplication::processEvents();

    QToolButton* section = requireControl<QToolButton>(window,
        QStringLiteral("rendererSection.outputExperiments"));
    section->click();
    QComboBox* outputPathProfile = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_path_profile"));
    QComboBox* outputPresentation = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_presentation"));
    QComboBox* outputRange = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_range"));
    QComboBox* outputTransportGamma = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_transport_gamma"));
    QComboBox* outputGamma = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_gamma"));
    const QString originalPresentation = outputPresentation->currentData().toString();
    const QString originalRange = outputRange->currentData().toString();
    const QString originalGamma = outputGamma->currentData().toString();
    selectData(outputPathProfile, QStringLiteral("proposed"));
    require(outputPresentation->currentData().toString() == originalPresentation &&
        outputRange->currentData().toString() == originalRange &&
        outputGamma->currentData().toString() == originalGamma,
        "Diagnostic preset changed an ordinary output or calibration control");
    QCheckBox* limitedG22 = requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_allow_limited_g22"));
    QCheckBox* noCompute = requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_disable_compute"));
    QCheckBox* force8Bit = requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_force_8bit_sdr_swapchain"));
    QCheckBox* vpOwned = requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.color.diagnostic_vp_owned_dxgi_presenter"));
    selectData(outputPresentation, QStringLiteral("direct"));
    selectData(outputRange, QStringLiteral("limited"));
    selectData(outputTransportGamma, QStringLiteral("2.2"));
    require(outputPathProfile->currentData().toString() == QStringLiteral("proposed"),
        "Editing ordinary output or display calibration changed the diagnostic preset");
    require(limitedG22->isChecked() && !limitedG22->isEnabled(), "Limited2.2 did not derive its read-only flag");
    noCompute->setChecked(true);
    force8Bit->setChecked(true);
    vpOwned->setChecked(true);
    require(outputPathProfile->currentData().toString() == QStringLiteral("custom"),
        "Editing a proposed output-path value did not select Custom");
    save(window);
    const QByteArray configured = readBytes(path);
    require(configured.contains("diagnostic_allow_limited_g22: true") &&
        configured.contains("diagnostic_disable_compute: true") &&
        configured.contains("diagnostic_force_8bit_sdr_swapchain: true") &&
        configured.contains("diagnostic_vp_owned_dxgi_presenter: true") &&
        configured.contains("output_transport_gamma: 2.2") &&
        configured.contains("output_path_profile: custom"),
        "Output experiment controls did not persist with the renderer profile");

    answerMessageBox(QMessageBox::Yes);
    requireControl<QPushButton>(window,
        QStringLiteral("config.vprenderer.color.output_experiments.reset_defaults"))->click();
    require(limitedG22->isChecked() && !noCompute->isChecked() &&
        !force8Bit->isChecked() && !vpOwned->isChecked(),
        "Restore Normal Diagnostics did not reset the output experiment controls");
    require(outputPathProfile->currentData().toString() == QStringLiteral("legacy"),
        "Restore Normal Diagnostics did not select normal diagnostics");
    require(outputPresentation->currentData().toString().compare(
        QStringLiteral("direct"), Qt::CaseInsensitive) == 0 &&
        outputRange->currentData().toString().compare(
        QStringLiteral("limited"), Qt::CaseInsensitive) == 0 &&
        outputTransportGamma->currentData().toString() == QStringLiteral("2.2") &&
        outputGamma->currentData().toString() == originalGamma,
        "Restore Normal Diagnostics changed ordinary output or calibration controls");
    save(window);
    const QByteArray restored = readBytes(path);
    require(restored.contains("diagnostic_allow_limited_g22: true") &&
        restored.contains("diagnostic_disable_compute: false") &&
        restored.contains("diagnostic_force_8bit_sdr_swapchain: false") &&
        restored.contains("diagnostic_vp_owned_dxgi_presenter: false") &&
        restored.contains("output_path_profile: legacy") &&
        restored.toLower().contains("output_presentation: direct") &&
        restored.toLower().contains("output_range: limited") &&
        restored.contains("output_transport_gamma: 2.2"),
        "Restored normal diagnostics changed ordinary output or calibration settings");
}

void testEmptyShortcutsSurviveNlsBackendEdit()
{
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create temporary directory");
    const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    require(QFile::copy(repositoryPath(QStringLiteral("VideoProcessor.cfg")), path),
        "Cannot copy the current NLS configuration");
    QByteArray contents = readBytes(path);
    contents.replace("\r\n", "\n");
    const QByteArray shortcuts("[shortcuts]\n");
    const qsizetype position = contents.indexOf(shortcuts);
    require(position >= 0, "Fixture has no shortcuts section");
    contents.insert(position + shortcuts.size(),
        "render.2: Shift+M\n"
        "video_conversion_off: \n"
        "video_conversion_p010:\n"
        "auto_set: \n"
        "pq_set: \n"
        "capture_4: \n"
        "capture_3: \n"
        "capture_1: \n");
    QFile fixture(path);
    require(fixture.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "Could not add empty shortcut fixture values");
    require(fixture.write(contents) == contents.size(),
        "Could not write empty shortcut fixture values");
    fixture.close();

    ConfigEditorWindow window(path, 0, true);
    QListWidget* modes = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.nls.modes"));
    QListWidgetItem* vertical = nullptr;
    for (int row = 0; row < modes->count(); ++row)
        if (modes->item(row)->data(Qt::UserRole).toString().compare(
            QStringLiteral("shader.nls.vertical"), Qt::CaseInsensitive) == 0)
            vertical = modes->item(row);
    require(vertical != nullptr, "NLS-V mode is missing");
    modes->setCurrentItem(vertical);
    QCoreApplication::processEvents();

    QLineEdit* hlsl = requireControl<QLineEdit>(window,
        QStringLiteral("config.shader.nls.hlsl_file"));
    hlsl->setText(QStringLiteral("NLS.hlsl"));
    QCoreApplication::processEvents();
    QPushButton* apply = requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"));
    require(apply->isEnabled(),
        "An NLS edit was disabled by explicitly empty shortcuts");
    apply->click();
    QCoreApplication::processEvents();

    const QByteArray saved = readBytes(path);
    require(saved.contains("hlsl_file: NLS.hlsl"),
        "The NLS backend filename was not saved");
    require(saved.contains("video_conversion_off: \n") &&
        saved.contains("video_conversion_p010:\n") &&
        saved.contains("auto_set: \n") &&
        saved.contains("pq_set: \n") &&
        saved.contains("capture_4: \n") &&
        saved.contains("capture_3: \n") &&
        saved.contains("capture_1: \n"),
        "Explicitly disabled shortcuts were not preserved");
}

void testOutputDiagnosticPresetCanInherit()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.selectPage(13);
    window.show();
    QCoreApplication::processEvents();

    requireControl<QPushButton>(window,
        QStringLiteral("config.vprenderer.color.add_profile"))->click();
    QCoreApplication::processEvents();
    QComboBox* outputPathProfile = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.output_path_profile"));
    selectData(outputPathProfile, QStringLiteral("proposed"));
    outputPathProfile->setCurrentIndex(0);
    save(window);

    const QByteArray configured = readBytes(path);
    require(!configured.contains("output_path_profile: \n") &&
        !configured.contains("output_path_profile:\n") &&
        !configured.contains("output_path_profile:\r\n"),
        "Selecting inherited diagnostics persisted an invalid empty output-path profile");
}

void testArOscillationProtectionRoundTrips()
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    QFile fixture(path);
    require(fixture.open(QIODevice::WriteOnly), "Cannot write the Zoom profile fixture");
    fixture.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
        "[vprenderer.zoom.Film]\nautomatic_crop: true\n# keep Zoom comment\n");
    fixture.close();
    const QString control = QStringLiteral("config.vprenderer.zoom.ar_oscillation_protection_seconds");
    {
        ConfigEditorWindow window(path, 0, true);
        window.selectPage(18);
        auto* duration = requireControl<QLineEdit>(window, control);
        require(duration->isEnabled() && duration->text() == "2", "Zoom did not default to two seconds");
        for (const QString& invalid : {QStringLiteral("-0.001"), QStringLiteral("20.001")})
        {
            duration->setText(invalid);
            require(!duration->hasAcceptableInput(), "Zoom accepted a duration outside 0 to 20 seconds");
        }
        for (const QString& valid : {QStringLiteral("0"), QStringLiteral("20"), QStringLiteral("1.25")})
        {
            duration->setText(valid);
            require(duration->hasAcceptableInput(), "Zoom rejected a supported duration");
        }
        save(window);
    }
    const auto saved = readBytes(path);
    require(saved.contains("ar_oscillation_protection_seconds: 1.25") && saved.contains("# keep Zoom comment"),
        "Zoom did not save the duration and preserve its profile comment");
    ConfigEditorWindow reopened(path, 0, true);
    reopened.selectPage(18);
    require(requireControl<QLineEdit>(reopened, control)->text() == "1.25",
        "Zoom did not restore the saved duration");
}

void testAutoPictureAlignmentRoundTrips()
{
    QTemporaryDir directory; const QString path=copyFixture(directory);
    {
        ConfigEditorWindow window(path,0,true); window.selectPage(4);
        auto* alignment=requireControl<QComboBox>(window,"config.vprenderer.viewport.vertical_alignment");
        auto* mode=requireControl<QComboBox>(window,"config.vprenderer.viewport.picture_alignment_mode");
        auto* padding=requireControl<QLineEdit>(window,"config.vprenderer.viewport.screen_edge_padding");
        require(mode->currentData().toString()=="manual" && mode->currentText()=="Raster edge",
            "Legacy config did not default to Raster edge");
        selectData(alignment,"bottom");
        padding->setText("280");
        require(padding->isEnabled(),"Raster edge padding disabled");
        selectData(mode,"auto");
        require(mode->currentText()=="Screen edge" && padding->isEnabled() && padding->text()=="280",
            "Screen edge did not use the same padding");
        padding->setText("-12");
        selectData(alignment,"center");
        require(!padding->isEnabled() && padding->text()=="-12","Center lost padding or allowed edits");
        selectData(alignment,"bottom");
        requireControl<QPushButton>(window,"config.vprenderer.viewport.picture_alignment_mode.reset_override")->click();
        QCoreApplication::processEvents();
        require(mode->currentText()=="Raster edge" && padding->isEnabled() && padding->text()=="-12",
            "Reset changed shared padding");
        selectData(mode,"auto");
        save(window);
        const auto bytes=readBytes(path);
        require(bytes.contains("picture_alignment_mode: auto") && bytes.contains("screen_edge_padding: -12") &&
            !bytes.contains("picture_offset_pixels"),"Alignment did not save one padding value");
        const QString images=qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
        if (!images.isEmpty()) { window.resize(1120,960); window.show(); QCoreApplication::processEvents();
            for(QWidget* parent=padding->parentWidget();parent;parent=parent->parentWidget())
                if(auto* scroll=qobject_cast<QScrollArea*>(parent)) { scroll->ensureWidgetVisible(mode,0,30); scroll->ensureWidgetVisible(padding,0,80); break; }
            QCoreApplication::processEvents();
            require(window.grab().save(QDir(images).filePath("auto-picture-alignment.png")),"Cannot capture Auto controls"); }
    }
    ConfigEditorWindow reopened(path,0,true); reopened.selectPage(4);
    require(requireControl<QComboBox>(reopened,"config.vprenderer.viewport.picture_alignment_mode")->currentData().toString()=="auto","Auto mode not restored");
    auto* padding=requireControl<QLineEdit>(reopened,"config.vprenderer.viewport.screen_edge_padding");
    require(padding->isEnabled() && padding->text()=="-12","Signed padding not restored");
}

void testScreenConfigSectionsAndInlineUnits()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.selectPage(4);
    window.show();
    QCoreApplication::processEvents();

    QToolButton* geometry = requireControl<QToolButton>(window,
        QStringLiteral("screenSection.geometry"));
    require(geometry->isChecked() &&
        geometry->text() == QStringLiteral("Screen geometry"),
        "Screen does not use the expected geometry section heading and state");
    require(requireControl<QWidget>(window,
        QStringLiteral("screenSection.geometry.content"))->isVisibleTo(&window) &&
        !window.findChild<QWidget*>(QStringLiteral("zoomSection.hdr_analysis.content")),
        "Screen geometry page contains Zoom content");
    require(window.findChild<QCheckBox*>(
        QStringLiteral("config.vprenderer.viewport.automatic_crop")) == nullptr,
        "Automatic black-bar crop was exposed as Screen geometry");

    window.selectPage(18);
    QCoreApplication::processEvents();
    QCheckBox* automaticCrop = requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.zoom.automatic_crop"));
    require(automaticCrop->accessibleName() ==
        QStringLiteral("Automatically crop black bars"),
        "Zoom does not expose the independent automatic black-bar crop option");
    require(!window.findChild<QWidget*>("config.vprenderer.zoom.hdr_peak_analysis_mode"),"HDR analysis must be moved out of Zoom");
    window.selectPage(19);QCoreApplication::processEvents();
    require(requireControl<QListWidget>(window,"config.vprenderer.subtitles.profiles")->count()==0,"Old Screen fixture unexpectedly has Subtitle profiles");
    requireControl<QPushButton>(window,"config.vprenderer.subtitles.add_profile")->click();
    QCoreApplication::processEvents();
    QToolButton* subtitles = requireControl<QToolButton>(window,
        QStringLiteral("subtitleSection.hdr_analysis"));
    require(!subtitles->isChecked() && subtitles->text() == QStringLiteral("HDR analysis"),
        "Zoom does not use the expected Subtitles section heading and state");
    subtitles->click();
    QCoreApplication::processEvents();
	QComboBox* hdrAnalysisMode = requireControl<QComboBox>(window,
		QStringLiteral(
			"config.vprenderer.subtitles.hdr_peak_analysis_mode"));
	require(hdrAnalysisMode->currentData().toString() == QStringLiteral("off") &&
		hdrAnalysisMode->accessibleName() ==
			QStringLiteral("HDR analysis protection") &&
		hdrAnalysisMode->count() == 3 &&
		hdrAnalysisMode->itemText(0) == QStringLiteral("Off") &&
		hdrAnalysisMode->itemData(0).toString() == QStringLiteral("off") &&
		hdrAnalysisMode->itemText(1) == QStringLiteral("Smart (Experimental)") &&
		hdrAnalysisMode->itemData(1).toString() == QStringLiteral("automatic") &&
		hdrAnalysisMode->itemText(2) == QStringLiteral("Percentage (Beta)") &&
		hdrAnalysisMode->itemData(2).toString() == QStringLiteral("fixed"),
		"Subtitle profiles do not expose the default-off exclusive HDR analysis modes");
	QLineEdit* hdrAnalysisHeight = requireControl<QLineEdit>(window,
		QStringLiteral(
			"config.vprenderer.subtitles.hdr_peak_analysis_height_percent"));
	require(hdrAnalysisHeight->text() == QStringLiteral("75") &&
		!hdrAnalysisHeight->isEnabled(),
		"HDR analysis height does not default to 75% or follow the disabled toggle");
	QComboBox* hdrAnalysisPosition = requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.subtitles.hdr_peak_analysis_position"));
	require(hdrAnalysisPosition->currentData().toString() == QStringLiteral("top") &&
		!hdrAnalysisPosition->isEnabled(),
		"HDR analysis position does not default to disabled Top");
    require(!window.findChild<QCheckBox*>("config.vprenderer.zoom.subtitle_fit"),
        "Subtitle fitting still exposed on Zoom");
	selectData(hdrAnalysisMode, QStringLiteral("fixed"));
	require(hdrAnalysisHeight->isEnabled(),
		"HDR analysis height did not enable in fixed-percentage mode");
	require(hdrAnalysisPosition->isEnabled(),
		"HDR analysis position did not enable in fixed-percentage mode");
	hdrAnalysisHeight->setText(QStringLiteral("70"));
	selectData(hdrAnalysisPosition, QStringLiteral("bottom"));
	selectData(hdrAnalysisMode, QStringLiteral("automatic"));
	require(!hdrAnalysisHeight->isEnabled() && !hdrAnalysisPosition->isEnabled(),
		"HDR fixed-percentage controls remained enabled in automatic-movement mode");
    save(window);
    const QByteArray saved = readBytes(path);

	require(saved.contains("hdr_peak_analysis_picture_only: false"),
		"Automatic mode did not disable fixed-percentage HDR analysis");
	require(saved.contains("hdr_peak_analysis_motion_compensation: true"),
		"Automatic movement mode was not persisted in Subtitles");
	require(saved.contains("hdr_peak_analysis_height_percent: 70"),
		"HDR active-picture analysis height was not persisted in Subtitles");
	require(saved.contains("hdr_peak_analysis_position: bottom"),
		"HDR analysis position was not persisted in Subtitles");

    QListWidget* profiles = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.subtitles.profiles"));
    if (profiles->count() > 1) profiles->setCurrentRow(1);
    QCoreApplication::processEvents();
    require(subtitles->isChecked(),
        "Subtitle section expansion state changed when selecting another profile");
}

void testSeparatedProfilesDoNotLeaveShortcutShellsBehind()
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    const QByteArray configuration =
        "[vprenderer.rendering]\n"
        "quality: high\n\n"
        "[vprenderer.scaling_only]\n"
        "shortcut: Shift+1\n"
        "upscaler: ewa_lanczos\n"
        "downscaler: ewa_lanczos\n\n"
        "[vprenderer.color_only]\n"
        "shortcut: Shift+2\n"
        "sdr_target_primaries: REC709\n\n"
        "[vprenderer.output_only]\n"
        "shortcut: Shift+3\n"
        "output_presentation: DIRECT\n\n"
        "[vprenderer.selector_only]\n"
        "shortcut: Shift+4\n\n"
        "[vprenderer.mixed]\n"
        "shortcut: Shift+5\n"
        "upscaler: bilinear\n"
        "peak_detection: off\n\n"
        "[vprenderer.viewport.scope]\n"
        "shortcut: F2\n"
        "screen_aspect: 2.35:1\n"
        "subtitle_fit: true\n\n"
        "[vprenderer.viewport.scope_and_crop]\n"
        "shortcut: Shift+2\n"
        "crop_narrower_content_to_fill_screen: true\n"
        "crop_narrower_content_aspect_limit: 2.20:1\n";
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
        file.write(configuration) == configuration.size(),
        "Cannot create separated-profile migration fixture");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    const auto hasProfile = [](QListWidget* profiles, const QString& section)
    {
        for (int index = 0; index < profiles->count(); ++index)
            if (profiles->item(index)->data(Qt::UserRole).toString().compare(
                section, Qt::CaseInsensitive) == 0)
                return true;
        return false;
    };
    QListWidget* rendering = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.profiles"));
    QListWidget* scaling = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.scaling.profiles"));
    QListWidget* color = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.color.profiles"));
    QListWidget* screen = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.viewport.profiles"));
    QListWidget* zoom = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.zoom.profiles"));

    require(!hasProfile(rendering, QStringLiteral("vprenderer.scaling_only")) &&
        !hasProfile(rendering, QStringLiteral("vprenderer.color_only")) &&
        !hasProfile(rendering, QStringLiteral("vprenderer.output_only")),
        "A moved-only profile remained selectable in Rendering");
    require(hasProfile(scaling, QStringLiteral("vprenderer.scaling.scaling_only")) &&
        hasProfile(color, QStringLiteral("vprenderer.color.color_only")) &&
        hasProfile(scaling, QStringLiteral("vprenderer.scaling.mixed")),
        "A separated owner did not receive its migrated profile");
    require(hasProfile(rendering, QStringLiteral("vprenderer.selector_only")) &&
        hasProfile(rendering, QStringLiteral("vprenderer.mixed")),
        "Migration dropped an intentional selector or a profile with explicit tone settings");
    require(hasProfile(screen, QStringLiteral("vprenderer.viewport.scope")) &&
        !hasProfile(screen, QStringLiteral("vprenderer.viewport.scope_and_crop")) &&
        !hasProfile(zoom, QStringLiteral("vprenderer.zoom.scope")) &&
        hasProfile(zoom, QStringLiteral("vprenderer.zoom.scope_and_crop")),
        "Screen and Zoom migration did not separate their selectable profiles");

    save(window);
    const QByteArray saved = readBytes(path);
    require(!saved.contains("[vprenderer.scaling_only]") &&
        !saved.contains("[vprenderer.color_only]") &&
        !saved.contains("[vprenderer.output_only]") &&
        !saved.contains("[vprenderer.viewport.scope_and_crop]"),
        "A selector-only source section survived separated-profile migration");
    require(saved.contains("[vprenderer.scaling.scaling_only]") &&
        saved.contains("[vprenderer.color.color_only]") &&
        saved.contains("[legacy_output.output_only]") &&
        saved.contains("[vprenderer.zoom.scope_and_crop]"),
        "Separated profile settings were not persisted in their new owners");
    ConfigEditorCore::ConfigDocument migrated;
    std::wstring error;
    require(migrated.Load(path.toStdWString(), error), "Cannot reopen migrated settings");
    require(migrated.Get("vprenderer.scaling.scaling_only", "shortcut") == "Shift+1" &&
        migrated.Get("vprenderer.color.color_only", "shortcut") == "Shift+2" &&
        migrated.Get("legacy_output.output_only", "output_presentation") == "DIRECT" &&
        migrated.Get("legacy_output.output_only", "shortcut") == "Shift+3",
        "A migrated owner lost its original shortcut or output setting");
    require(migrated.Get("vprenderer.selector_only", "shortcut") == "Shift+4" &&
        migrated.Get("vprenderer.mixed", "peak_detection") == "off",
        "Save removed an intentional selector or an explicit rendering setting");
    ConfigEditorWindow reopened(path, 0, true);
    auto* reopenedRendering = requireControl<QListWidget>(reopened, "config.vprenderer.profiles");
    require(hasProfile(reopenedRendering, QStringLiteral("vprenderer.selector_only")) &&
        hasProfile(reopenedRendering, QStringLiteral("vprenderer.mixed")) &&
        !hasProfile(reopenedRendering, QStringLiteral("vprenderer.scaling_only")),
        "Reopening did not preserve the migrated rendering profile list");
    require(!saved.contains("downscaler: ewa_lanczos") &&
        !saved.contains("downscaler: none"),
        "A removed downscaler survived migration instead of becoming Auto");
}

void testQueueUnitsAndLutControlsUseConsistentRows()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.selectPage(1);
    window.show();
    QCoreApplication::processEvents();

    auto* optimize = requireControl<QCheckBox>(window, "config.queue.optimize_startup_delay");
    require(optimize->isVisible() && optimize->isEnabled(),
        "Startup delay checkbox must be available on Queue outside Advanced");
    auto* correction = requireControl<QCheckBox>(window, "config.queue.correct_presentation_delay");
    require(correction->isVisible() && correction->isEnabled() &&
        !window.findChild<QCheckBox*>("config.general.optimize_startup_delay"),
        "Presentation correction must be editable per queue without a global toggle");
    require(!window.findChild<QToolButton*>("rendererSection.queueAdvanced") &&
        !window.findChild<QComboBox*>("config.queue.policy_preset"),
        "Queue settings must be directly editable without a preset or expander");
    for (const auto* key : {"lead_frames","startup_preroll_frames",
        "reset_after_render_restart_seconds","reset_queue_too_large_percent"})
        require(!window.findChild<QSpinBox*>(QStringLiteral("config.queue.") + QString::fromLatin1(key)),
            "Legacy queue tuning leaked into the main form");

    QSpinBox* queueDepth = requireControl<QSpinBox>(window,
        QStringLiteral("config.queue.queue_size"));
    QLabel* queueUnit = requireControl<QLabel>(window,
        QStringLiteral("config.queue.queue_size.unit"));
    QLabel* presentationUnit = requireControl<QLabel>(window,
        QStringLiteral("config.queue.presentation_queue_depth.unit"));
    const int fixedUnitFieldWidth = requireControl<QLineEdit>(window,
        QStringLiteral("config.vprenderer.subtitles.offset_pixels"))->minimumWidth();
    const QStringList queueValueKeys = {
        QStringLiteral("queue_size"),
        QStringLiteral("target_frames"),
        QStringLiteral("active_picture_lookahead_frames"),
        QStringLiteral("presentation_queue_depth"),
        QStringLiteral("expected_delay_ms")
    };
    for (const QString& key : queueValueKeys)
    {
        QSpinBox* value = requireControl<QSpinBox>(window,
            QStringLiteral("config.queue.") + key);
        require(value->minimumWidth() == fixedUnitFieldWidth &&
            value->maximumWidth() == fixedUnitFieldWidth &&
            value->alignment() == Qt::AlignRight,
            "Queue value controls do not use one consistent width and alignment");
    }
    require(queueDepth->suffix().isEmpty() &&
        queueUnit->text() == QStringLiteral("frames") &&
        presentationUnit->text() == QStringLiteral("frames"),
        "Queue units are still embedded in their value controls");
    // Qt can defer laying out children that have not yet entered the scroll viewport.
    for (auto* p = queueDepth->parentWidget(); p; p = p->parentWidget())
        if (auto* scroll = qobject_cast<QScrollArea*>(p)) {
            scroll->ensureWidgetVisible(correction, 0, 30);
            break;
        }
    QCoreApplication::processEvents();
    require(queueDepth->isVisible() && queueUnit->isVisible(),
        "Queue capacity must be visible in the profile form");
    require(!correction->visibleRegion().isEmpty() && !optimize->visibleRegion().isEmpty() &&
        optimize->mapTo(&window, QPoint()).y() < correction->mapTo(&window, QPoint()).y(),
        "The two queue delay checkboxes must be visible together on separate rows");
    require(queueUnit->mapTo(&window, QPoint()).x() >=
        queueDepth->mapTo(&window, QPoint(queueDepth->width(), 0)).x(),
        "Queue unit label is not aligned beside its bounded value input");
    const auto images = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!images.isEmpty())
        require(window.grab().save(QDir(images).filePath("queue-startup.png")), "Cannot capture Queue controls");

    window.selectPage(16);
	QToolButton* lutSection = requireControl<QToolButton>(window,
		QStringLiteral("rendererSection.calibration"));
    if (!lutSection->isChecked()) lutSection->click();
    QCoreApplication::processEvents();
	QCheckBox* enabled = requireControl<QCheckBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_enabled"));
	require(!enabled->isChecked(),
		"Display calibration LUT did not default to disabled");
	QComboBox* bt709 = requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_bt709"));
	QComboBox* p3 = requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_p3_d65"));
	QComboBox* bt2020 = requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_bt2020"));
	require(!bt709->isEnabled() && !p3->isEnabled() && !bt2020->isEnabled(),
		"Calibration LUT selectors are interactive on first open while disabled");
	enabled->click();
	require(bt709->currentData().toString() == QStringLiteral("none") &&
		p3->currentData().toString() == QStringLiteral("none") &&
		bt2020->currentData().toString() == QStringLiteral("none") &&
		bt709->currentText() == QStringLiteral("None") &&
		p3->currentText() == QStringLiteral("None") &&
		bt2020->currentText() == QStringLiteral("None"),
		"Unused calibration LUT slots still expose a fabricated default");
    auto* gamut = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.target_primaries"));
    selectData(gamut, QStringLiteral("REC709"));
    for (int settle = 0; settle < 4; ++settle) QCoreApplication::processEvents();
    const int slotX = bt709->mapTo(&window, QPoint()).x();
    const int slotWidth = bt709->width();
    selectData(gamut, QStringLiteral("P3_D65"));
    QCoreApplication::processEvents();
    for (int settle = 0; settle < 4; ++settle) QCoreApplication::processEvents();
    require(p3->mapTo(&window, QPoint()).x() == slotX && p3->width() == slotWidth,
        "Switching LUT gamut changed the visible dropdown geometry");
	require(bt709->isEnabled() && p3->isEnabled() && bt2020->isEnabled(),
		"Calibration LUT controls did not enable with the calibration stage");
	require(requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.tone_mapping"))->isEnabled() &&
		requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.peak_detection"))->isEnabled(),
		"Enabling calibration incorrectly disabled DTM or peak analysis");
	require(window.findChild<QComboBox*>(
		QStringLiteral("config.vprenderer.lut")) == nullptr &&
		window.findChild<QToolButton*>(
			QStringLiteral("rendererSection.calibrationLut")) == nullptr,
		"Legacy calibration inspection controls remain on the editor surface");
	enabled->click();
	require(!bt2020->isEnabled(),
		"Disabling calibration did not gate its selectors");
}

void testAllProfileListsShareActiveStatus()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QFile file(path);
    require(file.open(QIODevice::Append), "Cannot append profile status fixture");
    file.write("\n[lldv.StatusDefault]\ndolby_vision_tunnel: true\n[lldv.StatusOther]\ndolby_vision_tunnel: false\n"
        "[vprenderer.input.StatusDefault]\nlabel: First\n[vprenderer.input.StatusOther]\nlabel: Second\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* dv = requireControl<QListWidget>(window, "config.lldv.profiles");
    auto* dvTitle = requireControl<QLabel>(window, "config.lldv.selected_profile_status");
    require(dv->count() >= 2, "DV fixture lacks two profiles");
    // Every editor list must have the active-state delegate and consume the
    // same generic section collection; no per-page status allowlist is used.
    int tested = 0;
    for (const auto& group : ProfileGroups::Definitions())
    {
        const QString root = QString::fromLatin1(group.section);
        auto* list = window.findChild<QListWidget*>("config." + root + ".profiles");
        if (!list && group.shader)
            list = window.findChild<QListWidget*>("config." + root + ".modes");
        if (!list || list->count() == 0) continue;
        ++tested;
        require(typeid(*list->itemDelegate()) != typeid(QStyledItemDelegate),
            "Profile list still uses a plain delegate");
        const int last = list->count() - 1;
        list->setCurrentRow(last);
        const QString first = list->item(0)->data(Qt::UserRole).toString();
        const QString other = list->item(last)->data(Qt::UserRole).toString();
        auto publish = [&](const QString& section) {
            window.setActiveProfileSectionsForTesting(group.shader ? QStringList() : QStringList{section},
                group.shader ? QStringList{section} : QStringList());
        };
        publish(first);
        require(list->item(0)->data(Qt::UserRole + 12).toBool(), "Profile group has no default active marker");
        publish(other.toUpper());
        require(list->item(last)->data(Qt::UserRole + 12).toBool(), "Profile marker did not follow activation");
        if (last > 0) require(!list->item(0)->data(Qt::UserRole + 12).toBool(), "Previous marker did not clear");
        window.setActiveProfileSectionsForTesting({}, {}, false, false);
        require(!list->item(last)->data(Qt::UserRole + 12).toBool(), "Unavailable live status retained a stale marker");
    }
    require(tested >= 9, "Shared status regression skipped profile groups");
    const int last = dv->count() - 1;
    dv->setCurrentRow(last);
    const QString selected = dv->item(last)->data(Qt::UserRole).toString();
    window.setActiveProfileSectionsForTesting({selected});
    require(dvTitle->text().contains("(Active)"), "DV title does not use shared activation status");
    window.setActiveProfileSectionsForTesting({dv->item(0)->data(Qt::UserRole).toString()});
    require(dv->currentRow() == last && dvTitle->text().contains("(Not active)"),
        "DV activation changed the profile being edited or left its title active");
}

void testMotionProfileMarkerFollowsActivation()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QFile file(path);
    require(file.open(QIODevice::Append), "Cannot append motion profile fixture");
    file.write("\n[vprenderer.motion.ActivationDefault]\nsmooth_motion: auto\nframe_mixer: oversample\n[vprenderer.motion.ActivationTest]\nsmooth_motion: always\nframe_mixer: linear\ndeinterlace: off\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* list = requireControl<QListWidget>(window, "config.vprenderer.motion.profiles");
    auto* title = requireControl<QLabel>(window, "config.vprenderer.motion.selected_profile_status");
    require(list->count() >= 2, "Motion fixture must contain two profiles");
    const int last = list->count() - 1;
    const QString first = list->item(0)->data(Qt::UserRole).toString();
    const QString test = list->item(last)->data(Qt::UserRole).toString();
    auto publish = [&](const QString& section) {
        window.setActiveProfileStatusForTesting({}, {}, {}, {}, {}, false, {}, {}, {}, {}, {}, section);
    };
    list->setCurrentRow(last);
    publish(first);
    require(list->item(0)->data(Qt::UserRole + 12).toBool(), "Default Motion profile has no active marker");
    require(title->text().contains("Not active"), "Motion edit selection is confused with activation");
    publish(test.toUpper());
    require(list->item(last)->data(Qt::UserRole + 12).toBool() &&
        !list->item(0)->data(Qt::UserRole + 12).toBool(), "Motion marker did not follow activation");
    require(title->text().contains("(Active)"), "Activated Motion profile is still labelled inactive");
    publish({});
    require(!list->item(last)->data(Qt::UserRole + 12).toBool(), "Stale Motion marker survived missing status");
}

void testActiveProfileMarkersCoverRelevantLists()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    auto* motion = requireControl<QListWidget>(window, QStringLiteral("config.vprenderer.motion.profiles"));
    auto* queue = requireControl<QListWidget>(window, QStringLiteral("config.queue.profiles"));
    auto* renderer = requireControl<QListWidget>(window, QStringLiteral("config.vprenderer.profiles"));
    auto* scaling = requireControl<QListWidget>(window, QStringLiteral("config.vprenderer.scaling.profiles"));
    auto* color = requireControl<QListWidget>(window, QStringLiteral("config.vprenderer.color.profiles"));
    auto* output = requireControl<QListWidget>(window, QStringLiteral("config.vprenderer.color.profiles"));
    auto* viewport = requireControl<QListWidget>(window, QStringLiteral("config.vprenderer.viewport.profiles"));
    auto* shader = requireControl<QListWidget>(window, QStringLiteral("config.shader.nls.modes"));
    require(color->count() >= 2,
        "Color Config fixture does not expose distinct Rec.709 and BT.2020 profiles");
    window.setActiveProfileStatusForTesting(
        queue->item(0)->data(Qt::UserRole).toString(),
        renderer->item(0)->data(Qt::UserRole).toString(),
        color->item(0)->data(Qt::UserRole).toString(),
        viewport->item(0)->data(Qt::UserRole).toString(),
        { shader->item(0)->data(Qt::UserRole).toString() }, true, {},
        scaling->item(0)->data(Qt::UserRole).toString(),
        output->item(0)->data(Qt::UserRole).toString(), {}, {},
        motion->item(0)->data(Qt::UserRole).toString());
    require(motion->item(0)->data(Qt::UserRole + 12).toBool() &&
        queue->item(0)->data(Qt::UserRole + 12).toBool() &&
        renderer->item(0)->data(Qt::UserRole + 12).toBool() &&
        scaling->item(0)->data(Qt::UserRole + 12).toBool() &&
        color->item(0)->data(Qt::UserRole + 12).toBool() &&
        output->item(0)->data(Qt::UserRole + 12).toBool() &&
        viewport->item(0)->data(Qt::UserRole + 12).toBool() &&
        shader->item(0)->data(Qt::UserRole + 12).toBool(),
        "A resolved active profile did not receive its active marker");
    window.setActiveProfileStatusForTesting(
        queue->item(0)->data(Qt::UserRole).toString(),
        renderer->item(0)->data(Qt::UserRole).toString(),
        color->item(1)->data(Qt::UserRole).toString(),
        viewport->item(0)->data(Qt::UserRole).toString(),
        { shader->item(0)->data(Qt::UserRole).toString() });
    require(!color->item(0)->data(Qt::UserRole + 12).toBool() &&
        color->item(1)->data(Qt::UserRole + 12).toBool(),
        "The Color Config active marker did not follow a shortcut selection");

    window.selectPage(1);
    window.show();
    QCoreApplication::processEvents();
    queue->setCurrentRow(0);
    QCoreApplication::processEvents();
    const QRect row = queue->visualItemRect(queue->item(0));
    const QImage pixels = queue->viewport()->grab().toImage();
    const QColor dot = pixels.pixelColor(8, row.center().y());
    const QColor selectedBackground = pixels.pixelColor(2, row.center().y());
    require(dot.green() > dot.red() && dot.green() > dot.blue(),
        "The active marker was not painted as a green dot");
    require(selectedBackground.blue() > selectedBackground.red() &&
        selectedBackground.blue() > selectedBackground.green(),
        "The selected active row did not retain a full-width blue background");
}

void testActiveProfileOpensSelectedAfterLateStatusAndPreservesEdits()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    auto* renderer = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.profiles"));
    auto* zoom = requireControl<QListWidget>(window,
        QStringLiteral("config.vprenderer.zoom.profiles"));
    auto* rendererStatus = requireControl<QLabel>(window,
        QStringLiteral("config.vprenderer.selected_profile_status"));
    auto* zoomStatus = requireControl<QLabel>(window,
        QStringLiteral("config.vprenderer.zoom.selected_profile_status"));
    require(renderer->count() >= 2 && zoom->count() >= 2,
        "Profile fixture needs a nondefault Rendering and Zoom profile");
    require(renderer->currentRow() == 0 && zoom->currentRow() == 0,
        "Profile lists did not start with an editing selection");

    // A snapshot may arrive after the editor has built its initial pages.
    window.setActiveProfileStatusForTesting({}, {}, {}, {}, {}, true, {});
    require(renderer->currentRow() == 0 && zoom->currentRow() == 0,
        "An incomplete live snapshot moved the editing selection");
    const QString activeRenderer = renderer->item(1)->data(Qt::UserRole).toString();
    const QString activeZoom = zoom->item(1)->data(Qt::UserRole).toString();
    window.setActiveProfileStatusForTesting({}, activeRenderer, {}, {}, {},
        true, activeZoom);
    require(renderer->currentRow() == 1 && zoom->currentRow() == 1,
        "A late live snapshot did not select the active profiles");
    require(rendererStatus->text().endsWith(QStringLiteral("(Active)")) &&
        zoomStatus->text().endsWith(QStringLiteral("(Active)")),
        "The selected profile details did not show the live active state");

    renderer->setCurrentRow(0);
    zoom->setCurrentRow(0);
    window.setActiveProfileStatusForTesting({}, activeRenderer, {}, {}, {},
        true, activeZoom);
    require(renderer->currentRow() == 0 && zoom->currentRow() == 0,
        "A status refresh displaced the profile selected for editing");
    require(rendererStatus->text().endsWith(QStringLiteral("(Not active)")) &&
        zoomStatus->text().endsWith(QStringLiteral("(Not active)")),
        "The details label did not update after an editing selection");
    window.setActiveProfileStatusForTesting({},
        renderer->item(0)->data(Qt::UserRole).toString(), {}, {}, {}, true,
        zoom->item(0)->data(Qt::UserRole).toString());
    require(rendererStatus->text().endsWith(QStringLiteral("(Active)")) &&
        zoomStatus->text().endsWith(QStringLiteral("(Active)")),
        "A changed live profile did not refresh the selected details label");

    window.show();
    QCoreApplication::processEvents();
    window.hide();
    QCoreApplication::processEvents();
    window.show();
    QCoreApplication::processEvents();
    window.setActiveProfileStatusForTesting({}, activeRenderer, {}, {}, {},
        true, activeZoom);
    require(renderer->currentRow() == 1 && zoom->currentRow() == 1,
        "Reopening Config did not select the current active profiles");

    QTemporaryDir earlyDirectory;
    ConfigEditorWindow earlyWindow(copyFixture(earlyDirectory), 0, true);
    auto* earlyRenderer = requireControl<QListWidget>(earlyWindow,
        QStringLiteral("config.vprenderer.profiles"));
    auto* earlyZoom = requireControl<QListWidget>(earlyWindow,
        QStringLiteral("config.vprenderer.zoom.profiles"));
    earlyRenderer->setCurrentRow(1);
    earlyZoom->setCurrentRow(1);
    earlyWindow.setActiveProfileStatusForTesting({},
        earlyRenderer->item(0)->data(Qt::UserRole).toString(), {}, {}, {},
        true, earlyZoom->item(0)->data(Qt::UserRole).toString());
    require(earlyRenderer->currentRow() == 1 && earlyZoom->currentRow() == 1,
        "A delayed snapshot displaced a row already chosen for editing");
}

void testActiveShaderMarkersUseAuthoritativeSet()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    auto* shader = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.nls.modes"));
    require(shader->count() >= 3,
        "Shader fixture does not expose a default profile and two shader members");

    shader->setCurrentRow(2);
    const QString defaultProfile = shader->item(0)->data(Qt::UserRole).toString();
    const QString first = shader->item(1)->data(Qt::UserRole).toString();
    const QString second = shader->item(2)->data(Qt::UserRole).toString();

    window.setActiveProfileStatusForTesting({}, {}, {}, {}, { defaultProfile });
    require(shader->currentRow() == 2 &&
        shader->item(0)->data(Qt::UserRole + 12).toBool() &&
        !shader->item(2)->data(Qt::UserRole + 12).toBool(),
        "Default-profile activity was confused with the selected editing row");

    window.setActiveProfileStatusForTesting({}, {}, {}, {}, { first });
    require(!shader->item(0)->data(Qt::UserRole + 12).toBool() &&
        shader->item(1)->data(Qt::UserRole + 12).toBool() &&
        shader->currentRow() == 2,
        "A single active shader did not move independently of selection");

    window.setActiveProfileStatusForTesting({}, {}, {}, {}, { first, second });
    require(shader->item(1)->data(Qt::UserRole + 12).toBool() &&
        shader->item(2)->data(Qt::UserRole + 12).toBool(),
        "Multiple authoritative active shaders were collapsed to one row");

    window.setActiveProfileStatusForTesting({}, {}, {}, {}, { first }, false);
    for (int index = 0; index < shader->count(); ++index)
        require(!shader->item(index)->data(Qt::UserRole + 12).toBool(),
            "Unavailable shader state retained a guessed active marker");
}

void testActiveShaderStatusRejectsStaleGeneration()
{
    ActiveProfileStatus::Snapshot snapshot{};
    snapshot.rendererGeneration = 9;
    snapshot.shaderGeneration = 8;
    snapshot.shaderAvailable = 1;
    snapshot.shaderCount = 1;
    require(!ActiveProfileStatus::ShaderSetIsCurrent(snapshot),
        "A stale shader set was accepted for a newer renderer generation");
    snapshot.shaderGeneration = snapshot.rendererGeneration;
    require(ActiveProfileStatus::ShaderSetIsCurrent(snapshot),
        "A generation-current authoritative shader set was rejected");
}

void testStandaloneConfigAcceptsLiveActiveProfileStatus()
{
    ActiveProfileStatus::Publish(GetCurrentProcessId(), 1,
        { { "queue", "low_latency" }, { "display", "rec709" },
            { "color", "bt2020" } },
        7, true, { "shader.nls.nonlinear_stretch",
            "shader.future.member" }, "PQ (ST2084)", "BT2020", "test output", true, true, 42, "C:/test/VideoProcessor.cfg");
    ActiveProfileStatus::Snapshot snapshot;
    require(ActiveProfileStatus::Read(0, snapshot),
        "Standalone Config did not accept the live VP active-profile status");
    require(ActiveProfileStatus::ShaderSetIsCurrent(snapshot) &&
        snapshot.shaderCount == 2 &&
        std::string(snapshot.color) == "vprenderer.color.bt2020" &&
        std::string(snapshot.shaders[0]) == "shader.nls.nonlinear_stretch" &&
        std::string(snapshot.shaders[1]) == "shader.future.member",
        "Live status did not preserve the authoritative shader set");
    require(snapshot.calibrationStatusAvailable != 0 && snapshot.calibrationLutAttached != 0 &&
        snapshot.calibrationConfigIdentity == 42 && std::string(snapshot.calibrationConfigPath) == "C:/test/VideoProcessor.cfg",
        "Live status did not preserve structured LUT evidence and config identity");
    require(!ActiveProfileStatus::Read(GetCurrentProcessId() + 1, snapshot),
        "Active-profile status was accepted for the wrong VP process");
}

void testLutSelectorDiscoversInstallationLutFiles()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    const QString lutDirectory = directory.filePath(QStringLiteral("luts"));
    require(QDir().mkpath(lutDirectory), "Cannot create the temporary LUT directory");
    QFile lut(lutDirectory + QStringLiteral("/Test-Calibration.cube"));
    require(lut.open(QIODevice::WriteOnly), "Cannot create the temporary LUT fixture");
    lut.write("TITLE \"Test LUT\"\nLUT_3D_SIZE 2\n");
    lut.close();
	QByteArray configuration = readBytes(path);
	require(configuration.contains("[vprenderer.color.rec709]\n"),
		"Could not locate the renderer profile fixture baseline");
	configuration.replace("[vprenderer.color.rec709]\n",
		"[vprenderer.color.rec709]\ncalibration_lut_bt2020: luts\\Test-Calibration.cube\n");
	QFile configurationFile(path);
	require(configurationFile.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
		configurationFile.write(configuration) == configuration.size(),
		"Could not write the Windows-path LUT fixture");
	configurationFile.close();

	ConfigEditorWindow window(path, 0, true);
	QComboBox* selector = requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_bt2020"));
	require(selector->findData(QStringLiteral("luts/Test-Calibration.cube")) >= 0,
        "The LUT selector did not discover a .cube file from the installation LUT folder");
	require(selector->itemText(selector->findData(
		QStringLiteral("luts/Test-Calibration.cube"))) ==
		QStringLiteral("Test-Calibration"),
		"The LUT selector exposes its path or .cube extension");
	require(selector->currentData().toString() ==
		QStringLiteral("luts/Test-Calibration.cube"),
		"A valid hand-written Windows LUT path was not normalized and selected");
    require(requireControl<QPushButton>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut.open_folder"))->text() == QStringLiteral("Open LUT folder"),
        "The LUT folder action is missing");

	requireControl<QCheckBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_enabled"))->click();
    selectData(selector, QStringLiteral("luts/Test-Calibration.cube"));
    save(window);
	const QByteArray configured = readBytes(path);
	require(configured.contains(
		"calibration_lut_enabled: true") && configured.contains(
		"calibration_lut_bt2020: luts/Test-Calibration.cube"),
        "The LUT selector did not persist a configuration-relative path");
	require(QFile::remove(lut.fileName()),
		"Could not remove the temporary LUT fixture");
	QFileSystemWatcher* watcher = window.findChild<QFileSystemWatcher*>();
	require(watcher != nullptr, "The calibration LUT directory watcher is missing");
	require(QMetaObject::invokeMethod(watcher, "directoryChanged",
		Qt::DirectConnection, Q_ARG(QString, lutDirectory)),
		"Could not refresh calibration LUT selectors after file removal");
	require(selector->currentData().toString() == QStringLiteral("luts/Test-Calibration.cube") &&
		selector->currentText().startsWith(QStringLiteral("Missing:")),
		"A removed LUT was not preserved as a missing reference");
	require(readBytes(path).contains("calibration_lut_bt2020:"),
		"File watcher removed the saved LUT path");
}

void testInheritedCalibrationLutUsesEffectiveControlState()
{
	QTemporaryDir directory;
	const QString path = copyFixture(directory);
	QByteArray configuration = readBytes(path);
	const QByteArray baseline =
		"[vprenderer.color.rec709]\n"
		"calibration_lut_enabled: true\n"
		"calibration_lut_bt2020: luts/Missing-Calibration.cube\n";
	require(configuration.contains("[vprenderer.color.rec709]\n"),
		"Could not locate inherited calibration profile fixture baseline");
	configuration.replace("[vprenderer.color.rec709]\n", baseline);
	QFile file(path);
	require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
		file.write(configuration) == configuration.size(),
		"Could not write inherited calibration profile fixture");
	file.close();

	ConfigEditorWindow window(path, 0, true);
	QListWidget* profiles = requireControl<QListWidget>(window,
		QStringLiteral("config.vprenderer.color.profiles"));
	require(profiles->count() >= 2,
		"Inherited calibration fixture has no named variant");
	profiles->setCurrentRow(1);
	QCoreApplication::processEvents();
	QCheckBox* enabled = requireControl<QCheckBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_enabled"));
	QComboBox* slot = requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_bt2020"));
	QComboBox* internalToneMap = requireControl<QComboBox>(window,
		QStringLiteral("config.vprenderer.tone_mapping"));
	require(enabled->isChecked(),
		"Named profile does not display its inherited calibration enable state");
	require(slot->isEnabled() && internalToneMap->isEnabled(),
		"Calibration inheritance incorrectly disables DTM controls");
	require(slot->currentData().toString().isEmpty() &&
		slot->currentText().contains(QStringLiteral("Missing:")),
		"An inherited missing LUT path was not preserved as a missing reference");
	save(window);
	require(readBytes(path).contains("calibration_lut_bt2020:"),
		"Saving removed the inherited stale LUT path");
}

void testCalibrationLayoutKeepsIndependentLutSlots()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    auto* method = requireControl<QRadioButton>(window, "config.vprenderer.color.calibration_method.lut");
    auto* enabled = requireControl<QCheckBox>(window, "config.vprenderer.color.calibration_lut_enabled");
    auto* gamut = requireControl<QComboBox>(window, "config.vprenderer.color.target_primaries");
    auto* rec = requireControl<QComboBox>(window, "config.vprenderer.color.calibration_lut_bt709");
    auto* p3 = requireControl<QComboBox>(window, "config.vprenderer.color.calibration_lut_p3_d65");
    auto* bt = requireControl<QComboBox>(window, "config.vprenderer.color.calibration_lut_bt2020");
    enabled->setChecked(true);
    QCoreApplication::processEvents();
    require(method->isChecked(), "Calibration method did not reflect profile enablement");
    gamut->setCurrentIndex(gamut->findData("REC709"));
    require(!rec->isHidden() && p3->isHidden() && bt->isHidden(), "LUT layout did not select Rec709 slot");
    const QVariant savedRec = rec->currentData();
    gamut->setCurrentIndex(gamut->findData("P3_D65"));
    require(rec->isHidden() && !p3->isHidden() && bt->isHidden(), "LUT layout did not select P3 slot");
    require(rec->currentData() == savedRec, "Changing visible gamut modified the other LUT slot");
    enabled->setChecked(false);
    require(!method->isChecked() && rec->isHidden() && p3->isHidden() && bt->isHidden(),
        "Display calibration mode left LUT selectors visible");
}

void testChoiceLabelsAndVpRendererName()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QFile scaling(path);
    require(scaling.open(QIODevice::Append), "Cannot add named Scaling fixture");
    scaling.write("\n[vprenderer.scaling.Default]\nupscaler: ewa_lanczossharp\ndownscaler: hermite\nsigmoid: on\ndithering: blue_noise\ndisplay_bit_depth: output\n");
    scaling.close();
    ConfigEditorWindow window(path, 0, true);

    QComboBox* nominalRange = requireControl<QComboBox>(window,
        QStringLiteral("config.directshow.renderer_nominal_range"));
    require(nominalRange->itemText(0) == QStringLiteral("From input") &&
        nominalRange->itemData(0).toString() == QStringLiteral("AUTO"),
        "DirectShow adaptive range is not described as From input");
    require(nominalRange->findText(QStringLiteral("Default")) < 0,
        "DirectShow selector still contains a fabricated Default entry");

    QCheckBox* frameOffsetAuto = requireControl<QCheckBox>(window,
        QStringLiteral("config.directshow.frame_offset.auto"));
    QSpinBox* frameOffsetValue = requireControl<QSpinBox>(window,
        QStringLiteral("config.directshow.frame_offset.value"));
    require(!frameOffsetAuto->isTristate() && !frameOffsetAuto->isChecked() &&
        frameOffsetValue->isEnabled() && frameOffsetValue->value() == 90,
        "Fixed Frame offset is not presented as an editable numeric value");

    QComboBox* startStop = requireControl<QComboBox>(window,
        QStringLiteral("config.directshow.renderer_start_stop_time_method"));
    require(startStop->itemData(0).toString() == QStringLiteral("CLOCK_SMART") &&
        startStop->findText(QStringLiteral("Default")) < 0,
        "Start/stop selector does not use its first real mode as the fallback");

    QComboBox* peakDetection = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.peak_detection"));
    require(peakDetection->findText(QStringLiteral("Auto")) < 0 &&
        peakDetection->findText(QStringLiteral("AUTO")) < 0 &&
        peakDetection->findText(QStringLiteral("Standard")) >= 0 &&
        peakDetection->findData(QStringLiteral("default")) < 0,
        "Renderer selector exposes duplicate or inconsistently cased automatic choices");

    QComboBox* displayPrimaries = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.color.target_primaries"));
	require(displayPrimaries->count() == 3 &&
		displayPrimaries->currentData().toString() == QStringLiteral("REC709") &&
		displayPrimaries->findData(QStringLiteral("P3_D65")) >= 0 &&
        displayPrimaries->findText(QStringLiteral("Default"),
            Qt::MatchStartsWith) < 0,
        "Target gamut still exposes Default as a separate choice");
	require(requireControl<QLabel>(window,
		QStringLiteral("config.vprenderer.color.output_gamma.auto_status"))->text() ==
			QStringLiteral("Resolved: Follows accepted transport; see live output"),
		"Output gamma Auto control does not identify its effective policy");
	auto* calibrationEnabled = requireControl<QCheckBox>(window,
		QStringLiteral("config.vprenderer.color.calibration_lut_enabled"));
	calibrationEnabled->setChecked(true);
	QCoreApplication::processEvents();
	require(requireControl<QLabel>(window,
		QStringLiteral("config.vprenderer.color.output_gamma.auto_status"))->text() ==
			QStringLiteral("Resolved: Follows accepted transport; see live output"),
		"Calibration LUT enablement unexpectedly changed Auto gamma");
	calibrationEnabled->setChecked(false);
    require(requireControl<QCheckBox>(window, "config.vprenderer.color.sdr_adjust_gamma")->checkState() == Qt::Unchecked,
        "Saved automatic adjustment was not translated to passthrough");
    require(requireControl<QComboBox>(window, "config.vprenderer.color.sdr_input_transfer")->currentData() == "2.4",
        "Saved SDR automatic reference was not translated to 2.4");

    require(requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.scaling.display_bit_depth"))->currentData() == "output",
        "Scaling dither depth does not select the actual output-format policy");
    QLineEdit* targetWhiteLevel = requireControl<QLineEdit>(window,
        QStringLiteral("config.vprenderer.sdr_target_nits"));
    QLineEdit* targetBlackLevel = requireControl<QLineEdit>(window,
        QStringLiteral("config.vprenderer.sdr_black_nits"));
    QLabel* targetBlackStatus = requireControl<QLabel>(window,
        QStringLiteral("config.vprenderer.sdr_black_nits.auto_status"));
    targetWhiteLevel->setText(QStringLiteral("79"));
    targetBlackLevel->setText(QStringLiteral("Auto"));
    QCoreApplication::processEvents();
    require(targetBlackStatus->text() == QStringLiteral("Resolved: 0 nits (0.000001 nit internally)"),
        "Legacy Auto target black does not show the zero default and internal floor");
    QComboBox* upscaler = requireControl<QComboBox>(window,
        QStringLiteral("config.vprenderer.scaling.upscaler"));
    QLabel* upscalerStatus = requireControl<QLabel>(window,
        QStringLiteral("config.vprenderer.scaling.upscaler.auto_status"));
    for (const QString key : { QStringLiteral("upscaler"), QStringLiteral("downscaler"), QStringLiteral("sigmoid") })
    {
        auto* choice = requireControl<QComboBox>(window, "config.vprenderer.scaling." + key);
        require(choice->findData(QString()) < 0 && choice->findData("AUTO") < 0,
            "Scaling still offers a duplicate default or Auto choice");
        require(!choice->currentData().toString().isEmpty(), "Scaling did not select its actual effective algorithm");
    }
    selectData(upscaler, QStringLiteral("lanczos"));
    require(upscalerStatus->isHidden() && upscalerStatus->text().isEmpty(),
        "A policy preview remains visible for an explicit filter choice");

    QComboBox* shaderStage = requireControl<QComboBox>(window,
        QStringLiteral("config.shader.nls.stage"));
    require(shaderStage->findText(QStringLiteral("Before resize")) >= 0 &&
        shaderStage->findData(QStringLiteral("pre_resize")) >= 0 &&
        shaderStage->findText(QStringLiteral("pre_resize")) < 0,
        "Shader stage exposes its raw config token");

    for (QComboBox* choice : window.findChildren<QComboBox*>())
        for (int index = 0; index < choice->count(); ++index)
        {
            const QString visible = choice->itemText(index);
            require(visible != QStringLiteral("AUTO"),
                "A selector still exposes AUTO instead of Auto");
            if (!choice->isEditable())
                require(!visible.contains(u'_'),
                    "A known selector exposes a raw underscored config token");
        }
    for (QLineEdit* edit : window.findChildren<QLineEdit*>())
        require(edit->text() != QStringLiteral("AUTO"),
            "A text field still exposes AUTO instead of Auto");
    for (QCheckBox* check : window.findChildren<QCheckBox*>())
        require(!check->isTristate() || check->objectName() == "config.vprenderer.color.sdr_adjust_gamma",
            "An unrelated checkbox exposes an indeterminate third state");

    window.selectPage(4);
    QCheckBox* cropNarrower = requireControl<QCheckBox>(window,
        QStringLiteral("config.vprenderer.zoom.crop_narrower_content_to_fill_screen"));
    require(!cropNarrower->isTristate() &&
        cropNarrower->checkState() != Qt::PartiallyChecked,
        "A profile Boolean is exposed as a three-state checkbox");

    QComboBox* renderer = requireControl<QComboBox>(window,
        QStringLiteral("config.general.renderer"));
    frameOffsetAuto->setChecked(true);
    require(!frameOffsetValue->isEnabled(),
        "Automatic Frame offset did not disable the numeric value");
    selectData(renderer, QStringLiteral("VideoProcessor Renderer (Alpha)"));
    save(window);
    const QByteArray saved = readBytes(path);
    require(saved.contains("renderer: VP Renderer"),
        "Legacy Alpha renderer display name was not normalized when saved");
    require(saved.contains("frame_offset: AUTO") &&
        !saved.contains("frame_offset: Auto"),
        "Frame offset did not preserve the canonical AUTO token on disk");
}

void testLegacyRendererVisibilityDefaultsHiddenAndPreservesShortcuts()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);

    QCheckBox* hideLegacyRenderers = requireControl<QCheckBox>(window,
        QStringLiteral("config.general.hide_legacy_renderers"));
    require(hideLegacyRenderers->isChecked(),
        "Hide legacy renderers does not default to enabled when omitted");
    require(window.findChild<QLineEdit*>(
        QStringLiteral("config.shortcuts.render.1")) == nullptr,
        "A renderer shortcut was exposed without a visible discovered renderer");

    requireControl<QCheckBox>(window,
        QStringLiteral("config.general.fullscreen"))->setChecked(false);
    save(window);
    const QByteArray saved = readBytes(path);
    require(saved.contains("render.1: A") && saved.contains("render.2: M"),
        "Hidden renderer shortcuts were not preserved verbatim");
    require(!saved.contains("hide_legacy_renderers:"),
        "The editor wrote the unchanged default instead of preserving its omission");

    QTemporaryDir toggleDirectory;
    const QStringList filteredRenderers = {
        QStringLiteral("VP Renderer"), QStringLiteral("DirectShow - madVR") };
    QStringList allRenderers = {
        QStringLiteral("VP Renderer"), QStringLiteral("DirectShow - madVR"),
        QStringLiteral("Enhanced Video Renderer") };
    for (int index = 0; index < 128; ++index)
        allRenderers.push_back(QStringLiteral("Cached legacy renderer %1").arg(index));
    ConfigEditorWindow toggleWindow(copyFixture(toggleDirectory), 0, true,
        filteredRenderers, allRenderers);
    require(!QApplication::isEffectEnabled(Qt::UI_AnimateCombo),
        "Config left Qt's delayed combo-box animation enabled");
    QCheckBox* toggle = requireControl<QCheckBox>(toggleWindow,
        QStringLiteral("config.general.hide_legacy_renderers"));
    QComboBox* renderer = requireControl<QComboBox>(toggleWindow,
        QStringLiteral("config.general.renderer"));
    const int legacyIndex = renderer->findData(
        QStringLiteral("Enhanced Video Renderer"));
    auto* rendererList = qobject_cast<QListView*>(renderer->view());
    QLineEdit* legacyShortcut = requireControl<QLineEdit>(toggleWindow,
        QStringLiteral("config.shortcuts.render.3"));
    require(rendererList != nullptr && legacyIndex >= 0 &&
        legacyShortcut->isHidden(),
        "Renderer dropdown does not expose its cached list view");
    toggleWindow.show();
    for (QWidget* ancestor = renderer->parentWidget(); ancestor;
        ancestor = ancestor->parentWidget())
        if (auto* scrollArea = qobject_cast<QScrollArea*>(ancestor))
        {
            scrollArea->ensureWidgetVisible(renderer);
            break;
        }
    QCoreApplication::processEvents();
    require(renderer->isVisibleTo(&toggleWindow),
        "Renderer dropdown is not visible for the first-open latency test");
    QElapsedTimer firstOpenTimer;
    firstOpenTimer.start();
    renderer->showPopup();
    QCoreApplication::processEvents();
    const qint64 firstOpenElapsed = firstOpenTimer.elapsed();
    const std::string firstOpenFailure = QStringLiteral(
        "The cached renderer dropdown still performs deferred work on first open (%1 ms)")
        .arg(firstOpenElapsed).toStdString();
    require(firstOpenElapsed < 100,
        firstOpenFailure.c_str());
    renderer->hidePopup();
    const int cachedRendererCount = renderer->count();
    QElapsedTimer toggleTimer;
    toggleTimer.start();
    toggle->setChecked(false);
    require(toggleTimer.elapsed() < 100 &&
        !rendererList->isRowHidden(legacyIndex) &&
        !legacyShortcut->isHidden(),
        "Showing legacy renderers did not reveal cached UI rows");
    toggleTimer.restart();
    toggle->setChecked(true);
    require(toggleTimer.elapsed() < 100 &&
        rendererList->isRowHidden(legacyIndex) &&
        legacyShortcut->isHidden() &&
        renderer->count() == cachedRendererCount &&
        renderer->currentData().toString() == QStringLiteral("DirectShow - madVR"),
        "Hiding legacy renderers rebuilt the model or changed selection");
}

void testCustomShaderParametersExpandIntoPageScroll()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray configuration = readBytes(path);
    const qsizetype section = configuration.indexOf("[shader.nls.standard]\n");
    const qsizetype nextSection = configuration.indexOf("\n[", section + 1);
    require(section >= 0 && nextSection > section,
        "Standard shader section was not found in the fixture");
    QByteArray parameters;
    for (int index = 0; index < 24; ++index)
        parameters += "custom_parameter_" + QByteArray::number(index) + ": value\n";
    configuration.insert(nextSection + 1, parameters);
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "Cannot prepare long custom parameter fixture");
    require(file.write(configuration) == configuration.size(),
        "Cannot write long custom parameter fixture");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    window.resize(840, 500);
    window.show();
    QCoreApplication::processEvents();
    QListWidget* modes = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.nls.modes"));
    modes->setCurrentRow(1);
    QToolButton* parameterToggle = requireControl<QToolButton>(window,
        QStringLiteral("config.shader.nls.parameters_toggle"));
    parameterToggle->setChecked(true);
    QCoreApplication::processEvents();
    QTableWidget* table = requireControl<QTableWidget>(window,
        QStringLiteral("config.shader.nls.parameters"));
    require(table->rowCount() >= 24,
        "Long custom parameter list did not load");
    require(table->verticalScrollBarPolicy() == Qt::ScrollBarAlwaysOff,
        "Custom parameter table retained an internal vertical scrollbar");
    int rowHeight = 0;
    for (int row = 0; row < table->rowCount(); ++row)
        rowHeight += table->rowHeight(row);
    require(table->height() == table->frameWidth() * 2 +
        table->horizontalHeader()->height() + rowHeight,
        "Custom parameter table did not expand to show every row");

    QScrollArea* pageScroll = nullptr;
    for (QWidget* ancestor = table->parentWidget(); ancestor;
        ancestor = ancestor->parentWidget())
        if (auto* scroll = qobject_cast<QScrollArea*>(ancestor))
        {
            pageScroll = scroll;
            break;
        }
    require(pageScroll && pageScroll->verticalScrollBar()->maximum() > 0,
        "Long custom parameter list did not overflow the containing page");
}

void testUnchangedActiveProfileStatusDoesNotInvalidateLists()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true);
    auto* shader = requireControl<QListWidget>(window,
        QStringLiteral("config.shader.nls.modes"));
    require(shader->count() >= 3,
        "Shader fixture does not expose enough active-profile rows");

    const QString first = shader->item(1)->data(Qt::UserRole).toString();
    window.setActiveProfileStatusForTesting({}, {}, {}, {}, { first });
    int dataChanges = 0;
    QObject::connect(shader->model(), &QAbstractItemModel::dataChanged,
        [&dataChanges] { ++dataChanges; });

    window.setActiveProfileStatusForTesting({}, {}, {}, {}, { first });
    require(dataChanges == 0,
        "An unchanged active-profile snapshot invalidated the list model");

    const QString second = shader->item(2)->data(Qt::UserRole).toString();
    window.setActiveProfileStatusForTesting({}, {}, {}, {}, { second });
    require(dataChanges > 0,
        "A changed active-profile snapshot did not update the list model");
}

void testLegacyRendererVisibilityFiltersExistingUiImmediately()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    // Commit any fixture migration first so this test observes only the
    // visibility preference's apply classification.
    if (QPushButton* baselineApply = requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration")); baselineApply->isEnabled())
    {
        baselineApply->click();
        QCoreApplication::processEvents();
    }
    window.setRendererDiscoveryForTesting({
        QStringLiteral("VP Renderer"),
        QStringLiteral("DirectShow - madVR"),
        QStringLiteral("DirectShow - Video Renderer"),
        QStringLiteral("DirectShow - Video Mixing Renderer 9") }, {
        QStringLiteral("VP Renderer"),
        QStringLiteral("DirectShow - madVR") });
    QStackedWidget* pages = requireControl<QStackedWidget>(window,
        QStringLiteral("settingsPages"));
    pages->setCurrentIndex(7);
    QComboBox* renderer = requireControl<QComboBox>(window,
        QStringLiteral("config.general.renderer"));
    QComboBox* actionRenderer = requireControl<QComboBox>(window,
        QStringLiteral("config.actions.renderer"));
    const auto visibleComboItems = [](QComboBox* combo)
    {
        auto* view = qobject_cast<QListView*>(combo->view());
        require(view != nullptr, "Renderer combo does not use a list view");
        int count = 0;
        for (int index = 0; index < combo->count(); ++index)
            if (!view->isRowHidden(index)) ++count;
        return count;
    };
    const auto visibleRendererShortcuts = [&window]
    {
        int count = 0;
        for (QLineEdit* edit : window.findChildren<QLineEdit*>())
            if (edit->objectName().startsWith(QStringLiteral("config.shortcuts.render.")) &&
                !edit->isHidden())
                ++count;
        return count;
    };
    const int hiddenGeneralCount = visibleComboItems(renderer);
    const int hiddenActionCount = visibleComboItems(actionRenderer);
    const int hiddenShortcutCount = visibleRendererShortcuts();
    require(hiddenGeneralCount < renderer->count(),
        "The fixture exposes no hidden legacy renderer rows");
    QCheckBox* hideLegacyRenderers = requireControl<QCheckBox>(window,
        QStringLiteral("config.general.hide_legacy_renderers"));
    QElapsedTimer timer;
    timer.start();
    hideLegacyRenderers->setChecked(false);
    QCoreApplication::processEvents();
    const qint64 elapsedMs = timer.elapsed();

    require(requireControl<QComboBox>(window,
        QStringLiteral("config.general.renderer")) == renderer,
        "Toggling legacy renderer visibility replaced the General selector");
    require(requireControl<QComboBox>(window,
        QStringLiteral("config.actions.renderer")) == actionRenderer,
        "Toggling legacy renderer visibility replaced the Actions selector");
    require(elapsedMs < 250,
        "Filtering the cached renderer UI took 250 ms or longer");
    require(!requireControl<QCheckBox>(window,
        QStringLiteral("config.general.hide_legacy_renderers"))->isChecked(),
        "Immediate renderer filtering lost the checkbox state");
    require(requireControl<QStackedWidget>(window,
        QStringLiteral("settingsPages"))->currentIndex() == 7,
        "Filtering renderer-dependent controls changed the active editor page");
    require(visibleComboItems(renderer) > hiddenGeneralCount,
        "General did not immediately expose the cached legacy renderer rows");
    require(visibleComboItems(actionRenderer) > hiddenActionCount,
        "Actions did not immediately expose the cached renderer rows");
    require(visibleRendererShortcuts() > hiddenShortcutCount,
        "Shortcuts did not immediately expose the cached renderer rows");
    require(!requireControl<QLabel>(window,
        QStringLiteral("configurationEffectSummary"))->text().startsWith(
            QStringLiteral("Restart renderer:")),
        "The UI-only visibility preference still requests a renderer restart");
    require(requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"))->isEnabled(),
        "The immediately applied UI preference cannot be persisted");
}

void testDirectShowOnlyInputPersistsAndGeneralCanBeCleared()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    {
        ConfigEditorWindow window(path, 0, true);
        auto* general = requireControl<QComboBox>(window, QStringLiteral("config.general.video_conversion"));
        require(general->currentData().toString().isEmpty(), "DirectShow was promoted on load");
        selectData(requireControl<QComboBox>(window, QStringLiteral("config.directshow.video_conversion")), QStringLiteral("NONE"));
        selectData(general, QStringLiteral("V210_TO_P010"));
        requireControl<QPushButton>(window, QStringLiteral("applyConfiguration"))->click();
        QCoreApplication::processEvents();
        selectData(general, QString());
        requireControl<QPushButton>(window, QStringLiteral("applyConfiguration"))->click();
        QCoreApplication::processEvents();
    }
    ConfigEditorWindow reopened(path, 0, true);
    require(requireControl<QComboBox>(reopened, QStringLiteral("config.general.video_conversion"))->currentData().toString().isEmpty(), "General could not be cleared");
    require(requireControl<QComboBox>(reopened, QStringLiteral("config.directshow.video_conversion"))->currentData().toString() == QStringLiteral("NONE"), "DirectShow value moved on save/reopen");
    require(requireControl<QComboBox>(reopened, QStringLiteral("config.vprenderer.input_processing.video_conversion"))->currentData().toString().isEmpty(), "VP Renderer acquired a DirectShow override");
}

void testGeneralInputApplyPreservesBackendOverrides()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QFile file(path);
    require(file.open(QIODevice::Append),
        "Could not append the VP Renderer input override fixture");
    file.write("\n[vprenderer.input_processing]\nvideo_conversion: NONE\n");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    // Keep [general] without an explicit conversion default and save an
    // unrelated General edit. The two backend-specific values must remain
    // independent instead of being flattened into the shared default.
    QComboBox* switchRefreshRate = requireControl<QComboBox>(window,
        QStringLiteral("config.general.switch_refresh_rate"));
    const int always = switchRefreshRate->findData(QStringLiteral("always"));
    require(always >= 0, "The Always refresh-rate switching option is missing");
    switchRefreshRate->setCurrentIndex(always);
    const QString effectSummary = requireControl<QLabel>(window,
        QStringLiteral("configurationEffectSummary"))->text();
    const std::string effectFailure = QStringLiteral(
        "The legacy output migration is not labelled as a capture restart: %1")
        .arg(effectSummary).toStdString();
    require(effectSummary.startsWith(QStringLiteral("Restart capture:")),
        effectFailure.c_str());
    requireControl<QPushButton>(window, QStringLiteral("applyConfiguration"))->click();
    QCoreApplication::processEvents();

    const QByteArray saved = readBytes(path);
    const auto section = [&saved](const QByteArray& name)
    {
        const int begin = saved.indexOf(QByteArray("[") + name + QByteArray("]"));
        const int end = begin < 0 ? -1 : saved.indexOf(QByteArray("\n["), begin + 1);
        return begin < 0 ? QByteArray() : saved.mid(begin,
            end < 0 ? -1 : end - begin);
    };
    require(!section("general").contains("video_conversion:"),
        "Applying an unrelated General change wrote a conversion default");
    require(section("directshow").contains("video_conversion: V210_TO_P010"),
        "Applying a General change flattened the DirectShow conversion override");
    require(section("vprenderer.input_processing").contains("video_conversion: NONE"),
        "Applying a General change flattened the VP Renderer conversion override");
}

void testRenderingProfileRulesShownOnEachProfile()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create Rendering rule fixture");
    file.write("[state.lamp]\ndefault: low\n[state.lamp.low]\nlabel: Low\n[state.lamp.high]\nlabel: High\n");
    const QStringList conditions{
        QStringLiteral("${state.lamp} == \"low\" && ${screen_config} == \"Scope\""),
        QStringLiteral("${state.lamp} == \"high\" && ${screen_config} == \"16x9\"")
    };
    for (int index = 0; index < conditions.size(); ++index)
        file.write(QStringLiteral("[vprenderer.tone_%1]\nwhen: %2\n").arg(index).arg(conditions[index]).toUtf8());
    file.close();
    ConfigEditorWindow window(path, 0, true);
    window.show();
    window.selectPage(2);
    auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.profiles");
    auto* enabled = requireControl<QCheckBox>(window, "config.vprenderer.use_rule");
    auto* rule = requireControl<QPlainTextEdit>(window, "config.vprenderer.when");
    require(profiles->count() == conditions.size(), "Expected one selectable row per Rendering rule");
    for (int row = 0; row < profiles->count(); ++row)
    {
        profiles->setCurrentRow(row);
        QCoreApplication::processEvents();
        require(enabled->isChecked() && rule->isVisibleTo(&window) && rule->toPlainText() == conditions[row],
            "Use rule must reveal the selected Rendering profile's own condition");
    }
}

QDialog* openVariablePicker(ConfigEditorWindow& window, const QString& field)
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    auto* button = requireControl<QPushButton>(window, field + ".insertVariable");
    require(button->isEnabled() && button->text() == "${}" &&
        button->accessibleName() == "Insert Variable" && button->toolTip().contains("Ctrl+Space"),
        "Missing or disabled Insert Variable button");
    button->click();
    QCoreApplication::processEvents();
    auto* picker = requireControl<QDialog>(*button, "config.variablePicker");
    require(picker->isVisible(), "Picker must open");
    return picker;
}

bool offers(QDialog* picker, const QString& key)
{
    auto* items = requireControl<QListWidget>(*picker, "variableResults");
    for (int i = 0; i < items->count(); ++i)
        if (!items->item(i)->isHidden() && items->item(i)->data(Qt::UserRole).toString() == key)
            return true;
    return false;
}

void testVariablePicker()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create picker fixture");
    file.write("[state.lamp]\nlabel: Lamp\ndefault: low\n[state.lamp.low]\nlabel: Dim\n"
        "[state.lamp.high]\nlabel: Bright\n[vprenderer.night]\nwhen: ${state.lamp} == \"high\"\n"
        "[vprenderer.viewport.theater]\nlabel: Scope - Bottom\n"
        "[queue.film]\nwhen: ${source_rate} <= 30\n"
        "[actions.delay]\non: renderer.delay_ready\nrun: C:\\Tools\\set.cmd\n");
    file.close();
    ConfigEditorWindow window(path,0,true);
    window.resize(1080,760);
    window.show();
    window.selectPage(2);
    QCoreApplication::processEvents();
    const QString images = qEnvironmentVariable("VP_VARIABLE_SCREENSHOTS");
    auto* tone = requireControl<QPlainTextEdit>(window,"config.vprenderer.when");
    tone->selectAll();
    auto* p = openVariablePicker(window,tone->objectName());
    require(offers(p,"state.lamp") && offers(p,"screen_config") && !offers(p,"profile.display")
        && !offers(p,"previous.state.lamp") && !offers(p,"source_aspect"),
        "Tone Mapping must only offer contextual rendering variables");
    auto* groups = requireControl<QListWidget>(*p,"variableGroups");
    const auto states = groups->findItems("States", Qt::MatchExactly);
    require(states.size()==1, "Missing state category");
    groups->setCurrentItem(states.front());
    require(!offers(p,"width") && offers(p,"state.lamp"), "State category leaked source fields");
    if (!images.isEmpty()) p->grab().save(images+"/states.png");
    requireControl<QPushButton>(*p,"variableQuick.state.lamp.low")->click();
    require(tone->toPlainText()=="${state.lamp} == \"low\" ", "State shortcut must replace selection using value ID");

    tone->selectAll();
    p = openVariablePicker(window,tone->objectName());
    requireControl<QPushButton>(*p,"variableQuick.screen_config.Scope - Bottom")->click();
    require(tone->toPlainText()=="${screen_config} == \"Scope - Bottom\" ",
        "Screen quick choice must use the saved label rather than the section ID");
    int editors=0;
    for (auto* field : window.findChildren<QPlainTextEdit*>())
    {
        if (!field->objectName().endsWith(".when")) continue;
        auto* inlineButton = requireControl<QPushButton>(*field,field->objectName()+".insertVariable");
        require(inlineButton->parentWidget()==field, "Each rule must own its inline trigger");
        ++editors;
    }
    require(editors>=13, "Missing profile, shader or action editor");
    window.selectPage(1);
    QCoreApplication::processEvents();
    p = openVariablePicker(window,"config.queue.when");
    require(offers(p,"key") && offers(p,"actual_refresh") && offers(p,"renderer")
        && !offers(p,"state.lamp") && !offers(p,"screen_config") && !offers(p,"event"),
        "Ordinary rule must only show profile source variables");
    auto* list = requireControl<QListWidget>(*p,"variableResults");
    auto* queueRule = requireControl<QPlainTextEdit>(window,"config.queue.when");
    const auto key = list->currentItem()->data(Qt::UserRole).toString();
    auto* card = list->itemWidget(list->currentItem());
    auto* caption = card->findChild<QLabel*>();
    require(caption!=nullptr,"Picker row label missing");
    const QPoint local = caption->rect().center();
    const QPoint global = caption->mapToGlobal(local);
    QMouseEvent press(QEvent::MouseButtonPress,QPointF(local),QPointF(global),
        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(caption,&press);
    QMouseEvent release(QEvent::MouseButtonRelease,QPointF(local),QPointF(global),
        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(caption,&release);
    require(queueRule->toPlainText().contains("${"+key+"}") && !p->isVisible(),
        "Clicking the row label must insert the selected token");
    window.selectPage(7);
    QCoreApplication::processEvents();
    auto* field = requireControl<QPlainTextEdit>(window,"config.actions.when");
    auto* trigger = requireControl<QPushButton>(window,"config.actions.when.insertVariable");
    auto* run = requireControl<QLineEdit>(window,"config.actions.run");
    auto* argument = requireControl<QPushButton>(*run,"config.actions.run.insertVariable");
    const auto checkPlacement = [&] {
        QCoreApplication::processEvents();
        require(field->rect().contains(trigger->geometry()) &&
            field->viewport()->geometry().right() < trigger->x(),
            "Inline control overlaps rule text or lies outside the editor");
        auto* scroll = field->verticalScrollBar();
        if (scroll->isVisible())
            require(trigger->geometry().right() < scroll->mapTo(field,QPoint()).x(),
                "Inline control covers the scrollbar");
        require(run->rect().contains(argument->geometry()) &&
            run->width()-run->textMargins().right() <= argument->x(),
            "Command argument button overlaps command text");
    };
    checkPlacement();
    if (!images.isEmpty())
    {
        field->grab().save(images+"/condition-field.png");
        run->grab().save(images+"/command-field.png");
    }
    const auto program = run->text();
    window.resize(800,640);
    field->setPlainText(QString("${source_rate} >= 24 && ").repeated(28)+"${width} >= 1920");
    run->setText(program + QString(" --ratio ${source_aspect}").repeated(10));
    run->end(false);
    field->moveCursor(QTextCursor::End);
    checkPlacement();
    require(field->verticalScrollBar()->maximum()>0, "Wrapped rule must exercise scrolling");
    if (!images.isEmpty())
    {
        field->grab().save(images+"/wrapped-rule.png");
        run->grab().save(images+"/long-command.png");
    }
    field->clear();
    run->setText(program);
    window.resize(1080,760);
    checkPlacement();
    p = openVariablePicker(window,field->objectName());
    require(offers(p,"video_delay_ms") && !offers(p,"actual_refresh") && !offers(p,"key")
        && offers(p,"previous.state.lamp") && !offers(p,"previous.event"),
        "Action event eligibility differs from runtime");
    if (!images.isEmpty()) p->grab().save(images+"/actions.png");
    auto* search = requireControl<QLineEdit>(*p,"variableSearch");
    search->setText("excluding bars");
    require(offers(p,"source_aspect") && !offers(p,"previous.source_aspect"),
        "Search must match the short description");
    search->clear();
    requireControl<QPushButton>(*p,"variableCompare.source_aspect")->click();
    auto* value = requireControl<QComboBox>(*p,"variableValue");
    auto* apply = requireControl<QPushButton>(*p,"insertComparison");
    value->setEditText("2.30 || true");
    require(!apply->isEnabled(),"A numeric value must be a single number");
    value->setEditText("2.30");
    if (!images.isEmpty()) p->grab().save(images+"/comparison.png");
    apply->click();
    require(field->toPlainText()=="${source_aspect} >= 2.30 ","Numeric comparison missing");
    auto* startup = requireControl<QCheckBox>(window,"config.actions.evaluate_at_startup");
    startup->setChecked(true);
    p=openVariablePicker(window,"config.actions.run");
    require(!offers(p,"video_delay_ms") && !p->findChild<QPushButton*>("variableCompare.source_aspect"),
        "Arguments must respect startup and only offer raw tokens");
    p->reject();
    startup->setChecked(false);
    auto* events=requireControl<QListWidget>(window,"config.actions.on");
    for (int i=0; i<events->count(); ++i)
        events->item(i)->setCheckState(events->item(i)->data(Qt::UserRole).toString()=="refresh.applied" ?
            Qt::Checked : Qt::Unchecked);
    auto* command=requireControl<QLineEdit>(window,"config.actions.run");
    command->selectAll();
    p=openVariablePicker(window,command->objectName());
    require(offers(p,"actual_refresh") && offers(p,"requested_refresh") && offers(p,"previous_refresh")
        && !offers(p,"video_delay_ms"),"Refresh-specific arguments missing");
    search=requireControl<QLineEdit>(*p,"variableSearch");
    search->setText("requested_refresh");
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(search,&enter);
    require(command->text()=="C:\\Tools\\set.cmd ${requested_refresh} ","Program path overwritten");
    command->setText("C:\\Tools\\");
    require(!requireControl<QPushButton>(window,"config.actions.run.insertVariable")->isEnabled(),
        "Cannot insert arguments before an executable is present");
}


void testSourceAspectActionRoundTrip()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Unable to create aspect action fixture");
    file.write("[general]\npersist_profile_selection: false\n"
        "[actions.movie]\non: renderer.ready\nrun: C:\\Windows\\System32\\cmd.exe\n");
    file.close();
    const auto aspectEvent = [](ConfigEditorWindow& window) -> QListWidgetItem*
    {
        auto* events = requireControl<QListWidget>(window, "config.actions.on");
        for (int i = 0; i < events->count(); ++i)
            if (events->item(i)->data(Qt::UserRole).toString() == "source.aspect.changed")
                return events->item(i);
        throw std::runtime_error("Missing source picture aspect event");
    };
    const QString condition = "${source_aspect} >= 2.30 && ${previous.source_aspect} < 2.30";
    const QString command = "C:\\Windows\\System32\\cmd.exe ${source_aspect} ${previous.source_aspect}";
    {
        ConfigEditorWindow window(path, 0, true);
        window.selectPage(7);
        QCoreApplication::processEvents();
        auto* events = requireControl<QListWidget>(window, "config.actions.on");
        for (int i = 0; i < events->count(); ++i)
            events->item(i)->setCheckState(Qt::Unchecked);
        aspectEvent(window)->setCheckState(Qt::Checked);
        const auto insert = [&window](const QString& target, const QString& key)
        {
            auto* picker = openVariablePicker(window, target);
            auto* search = requireControl<QLineEdit>(*picker,"variableSearch");
            search->setText(key);
            require(offers(picker,key),"Missing picture aspect variable");
            QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
            QApplication::sendEvent(search,&enter);
        };

        auto* rule = requireControl<QPlainTextEdit>(window, "config.actions.when");
        const auto insertRatio = [&] { insert("config.actions.when","source_aspect"); };
        rule->setPlainText("leftOLDright");
        auto cursor = rule->textCursor();
        cursor.setPosition(7);
        cursor.setPosition(4,QTextCursor::KeepAnchor);
        rule->setTextCursor(cursor);
        insertRatio();
        require(rule->toPlainText()=="left ${source_aspect} right","Missing separators around selection");
        rule->undo();
        require(rule->toPlainText()=="leftOLDright","Insertion must undo in one step");
        rule->setPlainText("(\n\n\n\tOLD )");
        rule->find("OLD");
        insertRatio();
        require(rule->toPlainText()=="(\n\n\n\t${source_aspect} )","Existing whitespace changed");
        rule->setPlainText("(OLD)");
        rule->find("OLD");
        insertRatio();
        require(rule->toPlainText()=="(${source_aspect})","Grouping changed");
        rule->clear();
        insertRatio();
        rule->insertPlainText(">= 2.30 &&");
        insert("config.actions.when","previous.source_aspect");
        rule->insertPlainText("< 2.30");
        require(rule->toPlainText()==condition,"Expected ready-to-type expression separators");
        auto* run = requireControl<QLineEdit>(window, "config.actions.run");
        const QString program = run->text();
        run->setText(program+" --ar=OLD \"OLD\"");
        run->setSelection(program.size()+6,3);
        insert("config.actions.run","source_aspect");
        run->setSelection(run->text().lastIndexOf("OLD"),3);
        insert("config.actions.run","previous.source_aspect");
        require(run->text()==program+" --ar=${source_aspect} \"${previous.source_aspect}\"",
            "Picker broke a named or quoted argument");
        run->setText(program+" leftRIGHT");
        run->setCursorPosition(program.size()+5);
        insert("config.actions.run","source_aspect");
        require(run->text()==program+" left ${source_aspect} RIGHT","Joined command arguments");
        run->setText(program);
        run->end(false);
        insert("config.actions.run","source_aspect");
        insert("config.actions.run","previous.source_aspect");
        require(run->text()==command+" ","Repeated insertion must add exactly one separator");
        save(window);
    }
    ConfigEditorWindow reopened(path, 0, true);
    reopened.selectPage(7);
    QCoreApplication::processEvents();
    require(aspectEvent(reopened)->checkState() == Qt::Checked &&
        requireControl<QCheckBox>(reopened, "config.actions.enabled")->isChecked(),
        "Aspect action was disabled or lost its event on save");
    require(requireControl<QPlainTextEdit>(reopened, "config.actions.when")->toPlainText() == condition &&
        requireControl<QLineEdit>(reopened, "config.actions.run")->text() == command,
        "Aspect condition or command did not round trip");
}

void testActionsStateEditingRoundTrip()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "Unable to create Actions State fixture");
    file.write("[general]\npersist_profile_selection: true\n"
        "[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n"
        "[vprenderer.viewport.flat]\nscreen_aspect: 16:9\n"
        "[actions.scene]\non: renderer.ready\nrun: C:\\Windows\\System32\\cmd.exe /c exit 0\n");
    file.close();
    {
        ConfigEditorWindow window(path, 0, true);
        window.resize(1280, 900);
        window.show();
        const QString reviewImages = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
        const auto captureReview = [&](const char* name)
        {
            if (reviewImages.isEmpty()) return;
            QDir().mkpath(reviewImages);
            QCoreApplication::processEvents();
            require(window.grab().save(QDir(reviewImages).filePath(name)), "Could not capture Actions State review image");
        };
        window.selectPage(23);
        QCoreApplication::processEvents();
        answerInputDialog("Lamp Level");
        requireControl<QPushButton>(window, "config.state.add")->click();
        answerInputDialog("Low");
        requireControl<QPushButton>(window, "config.state.addValue")->click();
        answerInputDialog("High");
        requireControl<QPushButton>(window, "config.state.addValue")->click();
        auto* values = requireControl<QTableWidget>(window, "config.state.values");
        require(values->rowCount() == 2, "State value editor did not retain both values");
        auto* highShortcut = qobject_cast<QLineEdit*>(values->cellWidget(1, 1));
        auto* lowShortcut = qobject_cast<QLineEdit*>(values->cellWidget(0, 1));
        require(highShortcut && lowShortcut, "State shortcut fields are not directly editable");
        require(highShortcut->isVisibleTo(&window) && highShortcut->text().isEmpty() &&
            highShortcut->placeholderText().contains("Ctrl+F8"),
            "An empty state shortcut does not show a visible example");
        const auto clickAndType = [](QLineEdit* field, const QString& text)
        {
            const QPoint local = field->rect().center();
            const QPoint global = field->mapToGlobal(local);
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(local), QPointF(global),
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(field, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(local), QPointF(global),
                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(field, &release);
            for (const QChar character : text)
            {
                const int key = character.toUpper().unicode();
                QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier, QString(character));
                QKeyEvent up(QEvent::KeyRelease, key, Qt::NoModifier, QString(character));
                QApplication::sendEvent(field, &down);
                QApplication::sendEvent(field, &up);
            }
            QCoreApplication::processEvents();
        };
        clickAndType(highShortcut, "Ctrl+F8");
        require(highShortcut->text() == "Ctrl+F8", "Typing a shortcut did not edit its state value");
        clickAndType(lowShortcut, "Ctrl+F7");
        require(lowShortcut->text() == "Ctrl+F7", "A second value could not receive a shortcut");
        QKeyEvent selectAll(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
        QApplication::sendEvent(lowShortcut, &selectAll);
        QKeyEvent erase(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
        QApplication::sendEvent(lowShortcut, &erase);
        require(lowShortcut->text().isEmpty(), "Clearing a shortcut did not restore an empty value");
        selectData(requireControl<QComboBox>(window, "config.state.default"), "high");
        captureReview("actions-state-values.png");
        const QString customLabel = QStringLiteral("my_Lampe \u00e9co");
        auto* stateName = requireControl<QLineEdit>(window, "config.state.name");
        stateName->setText(customLabel);
        QMetaObject::invokeMethod(stateName, "editingFinished");
        values->item(1, 0)->setText(QStringLiteral("tr\u00e8s_High"));
        auto* stateTabs = requireControl<QTabWidget>(window, "config.state.tabs");
        stateTabs->setCurrentIndex(1);
        QCoreApplication::processEvents();
        auto* policy = requireControl<QComboBox>(window, "config.state.policy.state.lamp_level");
        const int useDefault = policy->findData(false);
        require(useDefault >= 0, "Use-default policy is missing");
        policy->setCurrentIndex(useDefault);
        captureReview("actions-state-startup.png");
        window.selectPage(7);
        QCoreApplication::processEvents();
        auto* events = requireControl<QListWidget>(window, "config.actions.on");
        bool foundState = false;
        for (int i = 0; i < events->count(); ++i)
            if (events->item(i)->data(Qt::UserRole).toString() == "state.lamp_level.changed")
            { events->item(i)->setCheckState(Qt::Checked); foundState = true; }
        require(foundState, "New custom-state event was absent from the Actions catalog");
        for (const char* group : { "input", "scaling", "motion", "display", "output_display", "color", "output", "viewport", "zoom", "subtitles", "queue", "lldv", "nls", "standard_shaders" })
        {
            const QString token = QStringLiteral("profile.") + QString::fromLatin1(group) + QStringLiteral(".changed");
            bool found = false;
            for (int i = 0; i < events->count(); ++i)
                found |= events->item(i)->data(Qt::UserRole).toString() == token;
            require(found, (QStringLiteral("Missing Actions event: ") + token).toStdString().c_str());
        }
        requireControl<QCheckBox>(window, "config.actions.evaluate_at_startup")->setChecked(true);
        selectData(requireControl<QComboBox>(window, "config.actions.type"), "profiles");
        requireControl<QPushButton>(window, "config.actions.addTarget")->click();
        auto* targetHost = requireControl<QWidget>(window, "config.actions.targets");
        auto groups = targetHost->findChildren<QComboBox*>("config.actions.targetGroup");
        auto profiles = targetHost->findChildren<QComboBox*>("config.actions.targetProfile");
        require(groups.size() == 1 && profiles.size() == 1, "Profile action target row was not created");
        selectData(groups.front(), "state.lamp_level");
        selectData(profiles.front(), "low");
        for (QWidget* ancestor = targetHost->parentWidget(); ancestor; ancestor = ancestor->parentWidget())
            if (auto* scroll = qobject_cast<QScrollArea*>(ancestor))
            { scroll->ensureWidgetVisible(targetHost); break; }
        captureReview("actions-state-action.png");
        save(window);
    }
    const QByteArray saved = readBytes(path);
    require(saved.contains("[state.lamp_level]") && saved.contains("default: high") &&
        saved.contains("[state.lamp_level.high]") && saved.contains("shortcut: Ctrl+F8") &&
        saved.contains("state.lamp_level: false") && saved.contains("state.lamp_level.changed") &&
        saved.contains("evaluate_at_startup: true") && saved.contains("state.lamp_level=low"),
        "State/action edits did not round-trip to configuration");
    {
        ConfigEditorWindow reopened(path, 0, true);
        reopened.selectPage(23);
        require(requireControl<QListWidget>(reopened, "config.state.groups")->count() == 1,
            "State did not reopen");
        require(requireControl<QComboBox>(reopened, "config.state.default")->currentData().toString() == "high",
            "State default did not reopen");
        auto* reopenedValues = requireControl<QTableWidget>(reopened, "config.state.values");
        require(requireControl<QLineEdit>(reopened, "config.state.name")->text() == QStringLiteral("my_Lampe \u00e9co") &&
            reopenedValues->item(1, 0)->text() == QStringLiteral("tr\u00e8s_High"),
            "State group and value labels must preserve their exact UTF-8 names");
        auto* reopenedHigh = qobject_cast<QLineEdit*>(reopenedValues->cellWidget(1, 1));
        auto* reopenedLow = qobject_cast<QLineEdit*>(reopenedValues->cellWidget(0, 1));
        require(reopenedHigh && reopenedHigh->text() == "Ctrl+F8", "Typed shortcut did not survive save and reopen");
        require(reopenedLow && reopenedLow->text().isEmpty() && reopenedLow->placeholderText().contains("Ctrl+F8"),
            "Cleared shortcut did not reopen empty with its example");
        reopened.selectPage(7);
        require(requireControl<QComboBox>(reopened, "config.actions.type")->currentData().toString() == "profiles",
            "Profile action did not reopen");
        require(requireControl<QCheckBox>(reopened, "config.actions.evaluate_at_startup")->isChecked(),
            "Startup action preference did not reopen");
    }
}

void testNewActionStartsUnconfigured()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.selectPage(7);
    window.show();
    QCoreApplication::processEvents();

    QStackedWidget* actionDetails = requireControl<QStackedWidget>(window,
        QStringLiteral("config.actions.details"));
    require(actionDetails->currentIndex() == 1,
        "A configured action did not show its editable details");

    QTimer::singleShot(0, []
    {
        for (QWidget* widget : QApplication::topLevelWidgets())
            if (auto* dialog = qobject_cast<QInputDialog*>(widget))
            {
                dialog->setTextValue(QStringLiteral("Test action"));
                dialog->accept();
                return;
            }
    });
    requireControl<QPushButton>(window, QStringLiteral("config.actions.add"))->click();
    QCoreApplication::processEvents();

    QListWidget* actions = requireControl<QListWidget>(window,
        QStringLiteral("config.actions.items"));
    require(actions->currentItem() && actions->currentItem()->text() ==
        QStringLiteral("Test action"), "New action was not selected");
    require(actionDetails->currentIndex() == 1,
        "The action editor did not appear after adding an action");
    require(!requireControl<QCheckBox>(window,
        QStringLiteral("config.actions.enabled"))->isChecked(),
        "New action was enabled before its draft was complete");
    QListWidget* events = requireControl<QListWidget>(window,
        QStringLiteral("config.actions.on"));
    for (int index = 0; index < events->count(); ++index)
        require(events->item(index)->checkState() == Qt::Unchecked,
            "New action fabricated an event selection");
    require(requireControl<QPlainTextEdit>(window,
        QStringLiteral("config.actions.when"))->toPlainText().isEmpty(),
        "New action fabricated a condition");
	requireControl<QLineEdit>(window,
		QStringLiteral("config.actions.coalesce_role"))->setText(
			QStringLiteral("test-state"));
	requireControl<QSpinBox>(window,
		QStringLiteral("config.actions.delay_seconds"))->setValue(2);

    events->item(0)->setCheckState(Qt::Checked);
    requireControl<QLineEdit>(window, QStringLiteral("config.actions.run"))
        ->setText(QStringLiteral("sd"));
    requireControl<QCheckBox>(window, QStringLiteral("config.actions.enabled"))
        ->setChecked(true);
    save(window);
    const QByteArray saved = readBytes(path);
    require(saved.contains("enabled: false") && saved.contains("run: sd") &&
		saved.contains("coalesce_role: test-state") &&
		saved.contains("delay_seconds: 2"),
        "Incomplete enabled action was not automatically saved as a disabled draft");
    require(!requireControl<QCheckBox>(window,
        QStringLiteral("config.actions.enabled"))->isChecked(),
        "Automatically drafted action still appeared enabled after saving");
}

void testEmptyActionsShowEmptyState()
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "Unable to create empty action fixture");
    file.write("[general]\n");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    window.selectPage(7);
    QCoreApplication::processEvents();
    requireControl<QListWidget>(window, QStringLiteral("config.actions.items"))->clearSelection();
    QStackedWidget* actionDetails = requireControl<QStackedWidget>(window,
        QStringLiteral("config.actions.details"));
    require(actionDetails->currentIndex() == 0,
        "An empty action list showed a disabled draft instead of the empty state");
}

void testMissingConfigurationCanBeCreatedFromEditor()
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    require(!QFileInfo::exists(path), "Missing-config fixture already exists");
    ConfigEditorWindow window(path, 0, true);
    window.show();
    QCoreApplication::processEvents();

    QPushButton* ok = requireControl<QPushButton>(window,
        QStringLiteral("okConfiguration"));
    QPushButton* apply = requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"));
    QLabel* status = requireControl<QLabel>(window,
        QStringLiteral("configurationStatus"));
    require(ok->isEnabled() && apply->isEnabled(),
        "Missing configuration was not exposed as a creatable document");
    require(!status->text().contains(QStringLiteral("not loaded"),
        Qt::CaseInsensitive), "Missing configuration still reports a load failure");

    apply->click();
    QCoreApplication::processEvents();
    require(QFileInfo::exists(path),
        "Apply did not create the missing VideoProcessor.cfg");
    require(status->text().contains(QStringLiteral("created safely"),
        Qt::CaseInsensitive), "First save did not report configuration creation");
    require(!hasPendingConfigurationChanges(window),
        "First save left the newly created configuration dirty");
    ConfigFile parsed;
    require(parsed.Load(path.toStdString()), "Generated config could not be reloaded");
    std::string error;
    std::vector<std::string> warnings;
    require(RendererConfigView(parsed).Validate(error, warnings), "Generated renderer config is invalid");
    require(warnings.empty(), "Generated configuration warns about its own policy location");
}

void testCleanApplyIsInactiveWithoutSavingOrNotifying()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    save(window); // Settle fixture migrations before observing clean Apply.
    require(!hasPendingConfigurationChanges(window), "Fixture did not settle before clean Apply");
    require(requireControl<QPushButton>(window,
        "config.vprenderer.color.calibration_lut.open_folder")->toolTip().contains(
            QStringLiteral("LUT file changes reload when you apply configuration changes or restart the renderer. Files are not monitored during playback.")),
        "The LUT help does not explain settings-change or renderer-restart reloads");
    const QByteArray original = readBytes(path);
    const QStringList filesBefore = QDir(directory.path()).entryList(QDir::Files);
    const QString eventName = QStringLiteral("Local\\VideoProcessor.ConfigTests.Apply.%1.%2")
        .arg(GetCurrentProcessId()).arg(GetTickCount64());
    struct TestHandle
    {
        HANDLE value;
        ~TestHandle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    } notification{CreateEventW(nullptr, FALSE, FALSE,
        eventName.toStdWString().c_str())};
    require(notification.value != nullptr, "Cannot create the isolated Apply notification event");
    window.setApplyNotificationEventForTesting(eventName);
    // Deny replacement and writes: clean Apply must neither save nor notify.
    TestHandle protectedConfig{CreateFileW(path.toStdWString().c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    require(protectedConfig.value != INVALID_HANDLE_VALUE, "Cannot protect the clean configuration");
    FILETIME writeBefore{};
    require(GetFileTime(protectedConfig.value, nullptr, nullptr, &writeBefore) != FALSE,
        "Cannot inspect the clean configuration timestamp");
    auto* apply = requireControl<QPushButton>(window, "applyConfiguration");
    window.show();
    QApplication::processEvents();
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        require(!apply->isEnabled(), "Clean Apply remained enabled");
        apply->click();
        QApplication::processEvents();
        require(WaitForSingleObject(notification.value, 0) == WAIT_TIMEOUT,
            "Clean Apply notified VideoProcessor");
        require(WaitForSingleObject(notification.value, 0) == WAIT_TIMEOUT,
            "The isolated Apply event did not auto-reset");
        require(window.isVisible() && !hasPendingConfigurationChanges(window),
            "Clean Apply closed the editor or manufactured unsaved changes");

    }
    requireControl<QPushButton>(window, "okConfiguration")->click();
    QApplication::processEvents();
    require(!window.isVisible() && WaitForSingleObject(notification.value, 0) == WAIT_TIMEOUT,
        "Clean OK notified VideoProcessor instead of only closing");
    window.show();
    QApplication::processEvents();
    auto* fullscreen = requireControl<QCheckBox>(window, "config.general.fullscreen");
    fullscreen->setChecked(!fullscreen->isChecked());
    require(hasPendingConfigurationChanges(window), "Cancel notification test did not edit the document");
    requireControl<QPushButton>(window, "cancelConfiguration")->click();
    QApplication::processEvents();
    require(!window.isVisible() && WaitForSingleObject(notification.value, 0) == WAIT_TIMEOUT,
        "Cancel notified VideoProcessor");
    FILETIME writeAfter{};
    require(GetFileTime(protectedConfig.value, nullptr, nullptr, &writeAfter) != FALSE &&
        CompareFileTime(&writeBefore, &writeAfter) == 0 && readBytes(path) == original &&
        QDir(directory.path()).entryList(QDir::Files) == filesBefore,
        "Clean Apply, clean OK or Cancel rewrote the configuration or created a backup");
}

void testRemoteApplyTracksPendingSettings()
{
    using namespace ConfigurationRpcProtocol;
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    {
        ConfigEditorWindow local(path, 0, true);
        save(local);
    }
    const std::string baseline = readBytes(path).toStdString();
    WSADATA data{};
    require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Cannot initialize the clean Apply RPC fixture");
    struct WinsockCleanup { ~WinsockCleanup() { WSACleanup(); } } cleanup;
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    require(listener != INVALID_SOCKET, "Cannot open the clean Apply RPC listener");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    require(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
        listen(listener, 1) == 0, "Cannot listen for clean Apply RPC");
    int addressBytes = sizeof(address);
    require(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &addressBytes) == 0,
        "Cannot inspect the clean Apply RPC port");
    std::atomic<bool> stop{false}, exactCandidate{false};
    std::atomic<unsigned int> applies{0};
    std::thread server([&]
    {
        const auto receiveExact = [](SOCKET client, uint8_t* bytes, size_t count)
        {
            while (count)
            {
                const int got = recv(client, reinterpret_cast<char*>(bytes), static_cast<int>(count), 0);
                if (got <= 0) return false;
                bytes += got; count -= got;
            }
            return true;
        };
        while (!stop.load())
        {
            fd_set readable; FD_ZERO(&readable); FD_SET(listener, &readable);
            timeval timeout{0, 50000};
            if (select(0, &readable, nullptr, nullptr, &timeout) <= 0) continue;
            const SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) break;
            const int clientTimeout = 1000;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
                reinterpret_cast<const char*>(&clientTimeout), sizeof(clientTimeout));
            std::array<uint8_t, HeaderBytes> header{};
            uint16_t operation = 0; uint32_t payloadBytes = 0;
            if (!receiveExact(client, header.data(), header.size()) ||
                !DecodeHeader(header.data(), header.size(), operation, payloadBytes))
            { closesocket(client); continue; }
            std::vector<uint8_t> payload(payloadBytes);
            if (!receiveExact(client, payload.data(), payload.size()))
            { closesocket(client); continue; }
            Frame response; response.operation = operation | ResponseFlag;
            if (operation == static_cast<uint16_t>(Operation::GetCapabilities))
            {
                Write16(response.payload, ConfigurationCompatibilityVersion);
                WriteString(response.payload, "1.3.test");
                for (int list = 0; list < 6; ++list) Write32(response.payload, 0);
            }
            else if (operation == static_cast<uint16_t>(Operation::GetConfig))
            {
                WriteString(response.payload, path.toStdString());
                WriteString(response.payload, baseline);
            }
            else if (operation == static_cast<uint16_t>(Operation::ApplyConfig))
            {
                size_t cursor = 2;
                std::string original, candidate;
                exactCandidate = payload.size() >= 2 &&
                    Read16(payload.data()) == ConfigurationCompatibilityVersion &&
                    ReadString(payload, cursor, original) && ReadString(payload, cursor, candidate) &&
                    cursor == payload.size() && original == baseline && candidate != baseline;
                ++applies;
                WriteString(response.payload, "Apply profiles live");
                response.payload.push_back(1);
            }
            std::vector<uint8_t> wire; Encode(response, wire);
            size_t sent = 0;
            while (sent < wire.size())
            {
                const int count = send(client, reinterpret_cast<const char*>(wire.data() + sent),
                    static_cast<int>(wire.size() - sent), 0);
                if (count <= 0) break;
                sent += count;
            }
            closesocket(client);
        }
        closesocket(listener);
    });
    struct StopServer
    {
        std::atomic<bool>& stop; std::thread& server;
        ~StopServer() { stop = true; if (server.joinable()) server.join(); }
    } join{stop, server};
    ConfigEditorWindow remote(path, 0, true, {}, {}, "127.0.0.1", ntohs(address.sin_port));
    require(!hasPendingConfigurationChanges(remote), (QStringLiteral("Remote baseline was not clean: %1; %2").arg(requireControl<QLabel>(remote, "configurationEffectSummary")->text(), requireControl<QLabel>(remote, "configurationStatus")->text()).toStdString()).c_str());
    auto* apply = requireControl<QPushButton>(remote, "applyConfiguration");
    require(!apply->isEnabled(), "Clean remote Apply was enabled");
    apply->click();
    require(applies.load() == 0, "Clean remote Apply sent an RPC");
    auto* fullscreen = requireControl<QCheckBox>(remote, "config.general.fullscreen");
    fullscreen->setChecked(!fullscreen->isChecked());
    require(apply->isEnabled() && hasPendingConfigurationChanges(remote),
        "Remote edit did not enable Apply");
    apply->click();
    require(applies.load() == 1 && exactCandidate.load(),
        "Remote Apply did not send its saved baseline and edited candidate");
    require(!apply->isEnabled() && !hasPendingConfigurationChanges(remote) &&
        readBytes(path).toStdString() == baseline,
        "Successful remote Apply did not disable, or changed the local file");
    apply->click();
    require(applies.load() == 1, "Saved remote Apply sent another RPC");
    remote.show();
    QApplication::processEvents();
    requireControl<QPushButton>(remote, "okConfiguration")->click();
    remote.show();
    QApplication::processEvents();
    requireControl<QPushButton>(remote, "cancelConfiguration")->click();
    require(applies.load() == 1, "Clean remote OK or Cancel sent an Apply RPC");
}

void testFailedApplyRetainsPendingSettings()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    save(window);
    auto* apply = requireControl<QPushButton>(window, "applyConfiguration");
    auto* fullscreen = requireControl<QCheckBox>(window, "config.general.fullscreen");
    fullscreen->setChecked(!fullscreen->isChecked());
    require(apply->isEnabled(), "Pending edit did not enable Apply");
    const QByteArray original = readBytes(path);
    struct TestHandle
    {
        HANDLE value;
        ~TestHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    } locked{CreateFileW(path.toStdWString().c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    require(locked.value != INVALID_HANDLE_VALUE, "Cannot protect the save-failure fixture");
    apply->click();
    QApplication::processEvents();
    require(apply->isEnabled() && hasPendingConfigurationChanges(window) && readBytes(path) == original,
        "Failed Apply cleared pending settings, disabled retry, or changed the file");
    CloseHandle(locked.value);
    locked.value = INVALID_HANDLE_VALUE;
    apply->click();
    QApplication::processEvents();
    require(!apply->isEnabled() && !hasPendingConfigurationChanges(window) && readBytes(path) != original,
        "Successful retry did not commit settings and disable Apply");
}

void testApplyOkCancelContract()
{
    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, 0, true);
        window.show();
        QCoreApplication::processEvents();

        QPushButton* ok = requireControl<QPushButton>(window,
            QStringLiteral("okConfiguration"));
        QPushButton* cancel = requireControl<QPushButton>(window,
            QStringLiteral("cancelConfiguration"));
        QPushButton* apply = requireControl<QPushButton>(window,
            QStringLiteral("applyConfiguration"));
        QWidget* footer = requireControl<QWidget>(window, QStringLiteral("footer"));
        QList<QPushButton*> footerButtons;
        for (int index = 0; index < footer->layout()->count(); ++index)
            if (auto* button = qobject_cast<QPushButton*>(
                footer->layout()->itemAt(index)->widget()))
                footerButtons.push_back(button);
        require(footerButtons.size() == 3 && footerButtons[0] == ok &&
            footerButtons[1] == cancel && footerButtons[2] == apply,
            "The footer does not contain exactly OK, Cancel, Apply in order");
        require(window.findChild<QPushButton*>(QStringLiteral("reloadConfiguration")) == nullptr &&
            window.findChild<QPushButton*>(QStringLiteral("validateConfiguration")) == nullptr,
            "Reload or Validate is still exposed in the editor footer");
        // The deployed fixture intentionally exercises migrations; commit
        // those first so this test begins at its last successfully saved form.
        if (apply->isEnabled())
        {
            apply->click();
            QCoreApplication::processEvents();
        }
        require(requireControl<QLabel>(window, QStringLiteral("configurationEffectSummary"))->text() ==
            QStringLiteral("No pending changes"),
            (std::string("Initial migration save did not succeed: ") +
                requireControl<QLabel>(window, QStringLiteral("configurationStatus"))->text().toStdString()).c_str());
        require(!apply->isEnabled(), "Clean Apply was available without pending settings");

        QCheckBox* fullscreen = requireControl<QCheckBox>(window,
            QStringLiteral("config.general.fullscreen"));
        fullscreen->setChecked(!fullscreen->isChecked());
        require(apply->isEnabled(), "Apply was not enabled by an edit");
        QLabel* effect = requireControl<QLabel>(window,
            QStringLiteral("configurationEffectSummary"));
        require(effect->text() == QStringLiteral(
            "Takes effect next start: Startup / input"),
            (std::string("The pending effect summary did not honestly classify the edit: ") + effect->text().toStdString() + " Status: " + requireControl<QLabel>(window, QStringLiteral("configurationStatus"))->text().toStdString()).c_str());

        apply->click();
        QCoreApplication::processEvents();
        require(window.isVisible(), "Apply closed the editor");
        require(!apply->isEnabled(), "Apply remained enabled after a successful save");
        require(effect->text() == QStringLiteral("No pending changes"),
            "The effect summary did not remain visible after Apply");
        require(requireControl<QLabel>(window,
            QStringLiteral("configurationStatus"))->text().contains(
                QStringLiteral("Takes effect when VideoProcessor next starts")),
            "VP-absent Apply did not report the next-start behavior");
        require(!requireControl<QLabel>(window,
            QStringLiteral("configurationStatus"))->text().contains(
                QStringLiteral("Backup:")),
            "Configuration save status still reports a backup path");

        // A clean OK closes without rewriting the file or creating another
        // backup/runtime notification.
        const QStringList backupsBefore = QDir(directory.path()).entryList(
            { QStringLiteral("VideoProcessor.cfg.backup-*") }, QDir::Files);
        ok->click();
        QCoreApplication::processEvents();
        require(!window.isVisible(), "Clean OK did not close the editor");
        require(QDir(directory.path()).entryList({ QStringLiteral("VideoProcessor.cfg.backup-*") },
            QDir::Files) == backupsBefore,
            "Clean OK performed an unnecessary save");
    }

    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, 0, true);
        window.show();
        QCoreApplication::processEvents();
        QPushButton* apply = requireControl<QPushButton>(window,
            QStringLiteral("applyConfiguration"));
        if (apply->isEnabled())
        {
            apply->click();
            QCoreApplication::processEvents();
        }
        const QByteArray original = readBytes(path);
        QCheckBox* fullscreen = requireControl<QCheckBox>(window,
            QStringLiteral("config.general.fullscreen"));
        const bool initial = fullscreen->isChecked();
        fullscreen->setChecked(!initial);
        requireControl<QPushButton>(window,
            QStringLiteral("cancelConfiguration"))->click();
        QCoreApplication::processEvents();
        require(!window.isVisible(), "Cancel did not close the editor");
        require(readBytes(path) == original, "Cancel changed the configuration file");
        window.show();
        QCoreApplication::processEvents();
        require(requireControl<QCheckBox>(window,
            QStringLiteral("config.general.fullscreen"))->isChecked() == initial,
            "Cancel retained the discarded working-copy value");
        require(!hasPendingConfigurationChanges(window),
            (QStringLiteral("Cancel retained a dirty working copy: %1; %2").arg(requireControl<QLabel>(window, "configurationEffectSummary")->text(), requireControl<QLabel>(window, "configurationStatus")->text()).toStdString()).c_str());
    }

    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, 0, true);
        window.show();
        QCoreApplication::processEvents();
        QPushButton* apply = requireControl<QPushButton>(window,
            QStringLiteral("applyConfiguration"));
        if (apply->isEnabled())
        {
            apply->click();
            QCoreApplication::processEvents();
        }
        QCheckBox* fullscreen = requireControl<QCheckBox>(window,
            QStringLiteral("config.general.fullscreen"));
        fullscreen->setChecked(!fullscreen->isChecked());
        QFile external(path);
        require(external.open(QIODevice::Append), "Cannot create external-save conflict");
        external.write("\n# external edit\n");
        external.close();
        const QStringList backupsBefore = QDir(directory.path()).entryList(
            { QStringLiteral("VideoProcessor.cfg.backup-*") }, QDir::Files);
        requireControl<QPushButton>(window,
            QStringLiteral("okConfiguration"))->click();
        QCoreApplication::processEvents();
        require(!window.isVisible(), "OK did not close after overwriting an external edit");
        const QByteArray saved = readBytes(path);
        require(saved.contains("fullscreen: false") && !saved.contains("# external edit"),
            "Config did not replace the externally edited file with its validated document");
        const QStringList backupsAfter = QDir(directory.path()).entryList(
            { QStringLiteral("VideoProcessor.cfg.backup-*") }, QDir::Files);
        require(backupsAfter == backupsBefore,
            "Overwriting an external edit created a timestamped backup");
    }

    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, 0, true);
        window.show();
        QCoreApplication::processEvents();
        QPushButton* apply = requireControl<QPushButton>(window,
            QStringLiteral("applyConfiguration"));
        if (apply->isEnabled()) save(window);
        const QByteArray before = readBytes(path);
        QCheckBox* sceneDetection = requireControl<QCheckBox>(window,
            QStringLiteral("config.general.scene_detect"));
        sceneDetection->setChecked(!sceneDetection->isChecked());
        requireControl<QPushButton>(window,
            QStringLiteral("okConfiguration"))->click();
        QCoreApplication::processEvents();
        require(!window.isVisible() && readBytes(path) != before,
            "Dirty OK did not commit successfully before closing");
    }
}

void testDirectShowOnlyEffectDoesNotRestartAlpha()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QByteArray contents = readBytes(path);
    contents.replace("renderer: DirectShow - madVR", "renderer: VP Renderer");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
        "Cannot create Alpha renderer fixture");
    require(file.write(contents) == contents.size(),
        "Cannot write Alpha renderer fixture");
    file.close();

    ConfigEditorWindow window(path, 0, true);
    QPushButton* apply = requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"));
    if (apply->isEnabled())
    {
        apply->click();
        QCoreApplication::processEvents();
    }
    QSpinBox* offset = requireControl<QSpinBox>(window,
        QStringLiteral("config.directshow.frame_offset.value"));
    offset->setValue(offset->value() + 1);
    QLabel* effect = requireControl<QLabel>(window,
        QStringLiteral("configurationEffectSummary"));
    require(effect->text() == QStringLiteral("Takes effect next start: DirectShow"),
        "A DirectShow-only edit incorrectly promised to restart Alpha");
}

void testInvalidRendererIsRejectedContinuously()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.reveal();
    QCoreApplication::processEvents();

    QPushButton* apply = requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"));
    if (apply->isEnabled())
    {
        apply->click();
        QCoreApplication::processEvents();
    }
    const QByteArray saved = readBytes(path);
    QPushButton* ok = requireControl<QPushButton>(window,
        QStringLiteral("okConfiguration"));
    QComboBox* renderer = requireControl<QComboBox>(window,
        QStringLiteral("config.general.renderer"));
    QLabel* status = requireControl<QLabel>(window,
        QStringLiteral("configurationStatus"));

    const QString savedRenderer = renderer->currentData().toString();
    require(!renderer->isEditable(),
        "Renderer discovery selector still accepts arbitrary typed values");
    renderer->addItem(QStringLiteral("DirectShow - madVR1a"),
        QStringLiteral("DirectShow - madVR1a"));
    selectData(renderer, QStringLiteral("DirectShow - madVR1a"));
    QCoreApplication::processEvents();
    require(status->text().contains(QStringLiteral("renderer 'DirectShow - madVR1a' was not discovered")) &&
        status->styleSheet().contains(QStringLiteral("#ff8d86")),
        "An invalid renderer did not immediately show the first validation error in red");
    require(!ok->isEnabled() && !apply->isEnabled(),
        "OK or Apply remained enabled for an invalid renderer");

    ok->click();
    apply->click();
    QCoreApplication::processEvents();
    require(window.isVisible() && readBytes(path) == saved,
        "An invalid renderer candidate was saved or closed the editor");

    selectData(renderer, QStringLiteral("VP Renderer"));
    require(ok->isEnabled() && apply->isEnabled(),
        "Choosing a different valid renderer did not restore OK and Apply");
    require(!status->styleSheet().contains(QStringLiteral("#ff8d86")),
        "Correcting the renderer did not clear the validation error styling");
    selectData(renderer, savedRenderer);
    require(ok->isEnabled() && !apply->isEnabled() && !hasPendingConfigurationChanges(window),
        "Restoring the saved renderer did not disable Apply and clear pending changes");
}

void testRendererDiscoveryOutageDoesNotBlockProfileEdits()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    // Production mode is important: test mode previously supplied a fallback
    // list and consequently masked this regression.
    ConfigEditorWindow window(path, 0, false);
    window.setRendererDiscoveryForTesting({}, {});
    QCoreApplication::processEvents();

    QPushButton* apply = requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"));
    QLineEdit* shortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.vprenderer.viewport.shortcut"));
    shortcut->setText(QStringLiteral("Ctrl+F8"));
    QCoreApplication::processEvents();

    require(apply->isEnabled(),
        "An empty renderer discovery result blocked an otherwise valid profile edit");
}

void testShortcutEffectsAreClassifiedLive()
{
    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, 0, true);
        QPushButton* apply = requireControl<QPushButton>(window,
            QStringLiteral("applyConfiguration"));
        if (apply->isEnabled()) save(window);

        requireControl<QLineEdit>(window,
            QStringLiteral("config.shortcuts.fullscreen_toggle"))
            ->setText(QStringLiteral("Ctrl+Alt+F11"));
        QLabel* effect = requireControl<QLabel>(window,
            QStringLiteral("configurationEffectSummary"));
        require(effect->text() == QStringLiteral("Apply shortcuts live: Shortcuts"),
            "A shortcut-only edit was not classified for live shortcut replacement");

        QSpinBox* queueSize = requireControl<QSpinBox>(window,
            QStringLiteral("config.queue.queue_size"));
        queueSize->setValue(queueSize->value() + 1);
        require(effect->text().startsWith(QStringLiteral("Reset queues:")) &&
            effect->text().contains(QStringLiteral("Queue")) &&
            effect->text().contains(QStringLiteral("Shortcuts")),
            "A mixed queue and shortcut edit did not show the strongest action");
    }

    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, 0, true);
        QPushButton* apply = requireControl<QPushButton>(window,
            QStringLiteral("applyConfiguration"));
        if (apply->isEnabled()) save(window);

        requireControl<QLineEdit>(window, QStringLiteral("config.queue.shortcut"))
            ->setText(QStringLiteral("Ctrl+Alt+F10"));
        require(requireControl<QLabel>(window,
            QStringLiteral("configurationEffectSummary"))->text() ==
                QStringLiteral("Apply shortcuts live: Queue"),
            "A queue-profile shortcut-only edit was misclassified as a queue reset");
    }
}

void testDisplayWarningAndErrorPrecedence()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.reveal();
    QCoreApplication::processEvents();

    QLabel* status = requireControl<QLabel>(window,
        QStringLiteral("configurationStatus"));
    QPushButton* ok = requireControl<QPushButton>(window,
        QStringLiteral("okConfiguration"));
    QPushButton* apply = requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"));
    require(status->text() == QStringLiteral("Warning: Display 'EPSON PJ' is not currently discoverable.") &&
        status->styleSheet().contains(QStringLiteral("#e0b45c")) && ok->isEnabled(),
        "An undiscovered display was not presented as a non-blocking advisory warning");

    QComboBox* renderer = requireControl<QComboBox>(window,
        QStringLiteral("config.general.renderer"));
    renderer->addItem(QStringLiteral("DirectShow - invalid"),
        QStringLiteral("DirectShow - invalid"));
    selectData(renderer, QStringLiteral("DirectShow - invalid"));
    require(status->text().contains(QStringLiteral("renderer 'DirectShow - invalid'")) &&
        !status->text().contains(QStringLiteral("Warning: Display")) &&
        status->styleSheet().contains(QStringLiteral("#ff8d86")) &&
        !ok->isEnabled() && !apply->isEnabled(),
        "A validation error did not override the display warning");

    selectData(renderer, QStringLiteral("DirectShow - madVR"));
    require(status->text().contains(QStringLiteral("Warning: Display 'EPSON PJ'")) &&
        status->styleSheet().contains(QStringLiteral("#e0b45c")) &&
        ok->isEnabled(),
        "Fixing all errors did not resurface the advisory display warning");
}

void testVideoOnlyStartupDefaultRoundTrips()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    QPushButton* apply = requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"));
    if (apply->isEnabled()) save(window);

    QCheckBox* fullscreen = requireControl<QCheckBox>(window,
        QStringLiteral("config.general.fullscreen"));
    QCheckBox* videoOnly = requireControl<QCheckBox>(window,
        QStringLiteral("config.general.noui"));
    require(videoOnly->text() == QStringLiteral("Start as Video Only") &&
        videoOnly->parentWidget() == fullscreen->parentWidget(),
        "Start as Video Only is missing from the startup presentation controls");

    videoOnly->setChecked(true);
    QLabel* effect = requireControl<QLabel>(window,
        QStringLiteral("configurationEffectSummary"));
    require(effect->text() == QStringLiteral(
        "Takes effect next start: Startup / input"),
        "Video Only did not report next-start-only behavior");
    save(window);
    require(readBytes(path).contains("noui: true"),
        "Video Only did not persist the canonical [general] noui key");

    ConfigEditorWindow reopened(path, 0, true);
    require(requireControl<QCheckBox>(reopened,
        QStringLiteral("config.general.noui"))->isChecked(),
        "Video Only did not round-trip through a reopened editor");
}

void testRemainingEffectSummaryPrecedence()
{
    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, 0, true);
        QPushButton* apply = requireControl<QPushButton>(window,
            QStringLiteral("applyConfiguration"));
        if (apply->isEnabled()) save(window);
        QLabel* effect = requireControl<QLabel>(window,
            QStringLiteral("configurationEffectSummary"));

        QSpinBox* queueSize = requireControl<QSpinBox>(window,
            QStringLiteral("config.queue.queue_size"));
        const int originalQueueSize = queueSize->value();
        queueSize->setValue(originalQueueSize + 1);
        require(effect->text() == QStringLiteral("Reset queues: Queue"),
            "A queue-only edit did not report a queue reset");
        queueSize->setValue(originalQueueSize);
        require(effect->text() == QStringLiteral("No pending changes") &&
            !apply->isEnabled(),
            "Reverting a queue edit did not disable Apply and clear its pending effect");

        QCheckBox* logging = requireControl<QCheckBox>(window,
            QStringLiteral("config.logging.enabled"));
        logging->setChecked(!logging->isChecked());
        require(effect->text() == QStringLiteral(
            "Apply logging live: Logging"),
            "A logging-only edit did not report the live logging action");
    }

    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, 0, true);
        QPushButton* apply = requireControl<QPushButton>(window,
            QStringLiteral("applyConfiguration"));
        if (apply->isEnabled()) save(window);
        requireControl<QLineEdit>(window,
            QStringLiteral("config.shortcuts.fullscreen_toggle"))
            ->setText(QStringLiteral("Ctrl+Alt+F11"));
        selectData(requireControl<QComboBox>(window,
            QStringLiteral("config.general.renderer")),
            QStringLiteral("VP Renderer"));
        QLabel* effect = requireControl<QLabel>(window,
            QStringLiteral("configurationEffectSummary"));
        require(effect->text().startsWith(QStringLiteral("Restart renderer:")) &&
            effect->text().contains(QStringLiteral("Shortcuts")) &&
            effect->text().contains(QStringLiteral("Startup / input")),
            "A renderer plus shortcut edit did not report the strongest restart action");
    }
}

QString accessibleName(QWidget* widget)
{
    QAccessibleInterface* interface = QAccessible::queryAccessibleInterface(widget);
    return interface ? interface->text(QAccessible::Name).trimmed() : QString();
}

QShortcut* shortcutFor(ConfigEditorWindow& window, const QKeySequence& sequence)
{
    for (QShortcut* shortcut : window.findChildren<QShortcut*>())
        if (shortcut->key() == sequence) return shortcut;
    return nullptr;
}

void testResponsiveWorkspacesPreserveEditsAndFit()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    QFile extra(path);
    require(extra.open(QIODevice::Append), "Cannot add long profile names");
    for (int i = 0; i < 3; ++i)
        extra.write(QStringLiteral("\n[vprenderer.Comparison%1%2]\ntone_mapping: spline\n")
            .arg(i).arg(QString(50, QChar('W'))).toUtf8());
    extra.close();
    const QByteArray originalBytes = readBytes(path);
    ConfigEditorWindow window(path, 0, true);
    selectData(requireControl<QComboBox>(window, "config.general.renderer"), "VP Renderer");
    auto* toneToggle = requireControl<QToolButton>(window, "rendererSection.toneMapping");
    toneToggle->setChecked(true);
    window.resize(1920, 1080);
    window.show(); window.selectPage(2);
    for (int n = 0; n < 5; ++n) QApplication::processEvents();
    auto* pages = requireControl<QStackedWidget>(window, "settingsPages");
    auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.profiles");
    auto* edit = requireControl<QLineEdit>(window, "config.vprenderer.shortcut");
    const int row = profiles->count() > 1 ? 1 : 0;
    profiles->setCurrentRow(row);
    edit->setText(QStringLiteral("Ctrl+Alt+F9"));
    const QString text = edit->text();
    require(!window.findChild<QComboBox*>("settingsNavigationCompact") &&
        !window.findChild<QComboBox*>("config.vprenderer.profiles.compact") &&
        !window.findChild<QTabBar*>("workspaceViewTabs"), "Dropdown/tabbed replacement navigation remains");
    const QString images = qEnvironmentVariable("VP_RESPONSIVE_SCREENSHOTS");
    if (!images.isEmpty()) { QDir().mkpath(images); window.grab().save(images + "/docked-1920.png"); }
    requireControl<QAbstractButton>(window, "workspaceAdvancedToggle")->click();
    // Explicit sizes below exercise responsive layout, not the platform's
    // maximized work area (which can be smaller on a scaled offscreen desktop).
    window.showNormal();
    auto* compare = requireControl<QPushButton>(window, "toneCharts.compareAdd");
    for (int n = 0; n < 3; ++n)
    {
        QMetaObject::invokeMethod(compare->menu(), "aboutToShow", Qt::DirectConnection);
        for (auto* action : compare->menu()->actions())
            if (action->isEnabled() && action->text().startsWith("Comparison", Qt::CaseInsensitive))
            { action->trigger(); break; }
    }
    for (const QSize size : { QSize(1920, 1080), QSize(1440, 900), QSize(1280, 720),
        QSize(1040, 700), QSize(800, 600), QSize(760, 540), QSize(1920, 1080) })
    {
        std::cerr << "RESIZE " << size.width() << "x" << size.height() << std::endl;
        window.resize(size); window.selectPage(2);
        for (int n = 0; n < 6; ++n) QApplication::processEvents();
        require(profiles->currentRow() == row && edit->text() == text,
            "Docking changed profile selection or discarded an unsaved edit");
        auto* settings = pages->currentWidget()->findChild<QScrollArea*>("workspaceSettingsViewport");
        auto* charts = pages->currentWidget()->findChild<QScrollArea*>("workspaceChartsViewport");
        require(settings && charts && settings->isVisibleTo(&window) && charts->isVisibleTo(&window),
            "Advanced settings and charts must remain available together");
        require(settings->width() >= 320 && charts->width() >= 320,
            "Docking squeezed settings or charts below a usable width");
        if (settings->horizontalScrollBar()->maximum() || charts->horizontalScrollBar()->maximum())
        {
            if (!images.isEmpty()) window.grab().save(images + "/overflow.png");
            throw std::runtime_error(QStringLiteral("Horizontal overflow at %1: settings %2/%3, charts %4/%5")
                .arg(size.width()).arg(settings->width()).arg(settings->horizontalScrollBar()->maximum())
                .arg(charts->width()).arg(charts->horizontalScrollBar()->maximum()).toStdString());
        }
        require(requireControl<QAbstractButton>(window, "settingsRailExpand")->isVisibleTo(&window),
            "Collapsed settings rail disappeared");
        require(requireControl<QAbstractButton>(window, "config.vprenderer.profiles.railExpand")->isVisibleTo(&window),
            "Collapsed profiles rail disappeared");
        if (qEnvironmentVariableIsSet("VP_REQUIRE_CHART_RUNTIME"))
            require(compare->isVisibleTo(&window), "Real chart runtime unavailable");
        if (!images.isEmpty()) window.grab().save(images + QStringLiteral("/advanced-%1.png").arg(size.width()));
        charts->verticalScrollBar()->setValue(charts->verticalScrollBar()->maximum());
        QApplication::processEvents();
        if (!images.isEmpty()) window.grab().save(images + QStringLiteral("/charts-bottom-%1.png").arg(size.width()));
        auto* chartTabs = requireControl<QTabBar>(window, "toneChartsTabs");
        chartTabs->setCurrentIndex(1);
        for (int n = 0; n < 3; ++n) QApplication::processEvents();
        require(charts->horizontalScrollBar()->maximum() == 0, "Colour charts overflow horizontally");
        if (!images.isEmpty()) window.grab().save(images + QStringLiteral("/colour-%1.png").arg(size.width()));
        chartTabs->setCurrentIndex(0); charts->verticalScrollBar()->setValue(0);
        auto* ok = requireControl<QPushButton>(window, "okConfiguration");
        require(window.rect().contains(QRect(ok->mapTo(&window, QPoint()), ok->size())),
            "Footer actions leave the window");
        for (int page = 0; page < pages->count(); ++page)
        {
            std::cerr << "PAGE " << page << std::endl;
            window.selectPage(page);
            for (int n = 0; n < 4; ++n) QApplication::processEvents();
            auto* viewport = qobject_cast<QScrollArea*>(pages->currentWidget());
            if (viewport && viewport->horizontalScrollBar()->maximum() != 0)
                throw std::runtime_error(QStringLiteral("Page %1 overflows horizontally at %2px (%3px)")
                    .arg(page).arg(size.width()).arg(viewport->horizontalScrollBar()->maximum()).toStdString());
        }
    }
    require(readBytes(path) == originalBytes, "Docking wrote the source configuration");
}

void testLeftDocksRestoreManualChoicesAndDrawerEditing()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    const QByteArray originalBytes = readBytes(path);
    ConfigEditorWindow window(path, 0, true);
    selectData(requireControl<QComboBox>(window, "config.general.renderer"), "VP Renderer");
    window.resize(1920, 1080); window.show(); window.selectPage(2);
    auto events = [] { for (int n = 0; n < 5; ++n) QApplication::processEvents(); };
    events();
    auto* workspace = dynamic_cast<AdaptiveProfileWorkspace*>(
        requireControl<QWidget>(window, "workspace.config.vprenderer.profiles"));
    AdaptiveNavigationHost* navigation = nullptr;
    for (auto* widget : window.findChildren<QWidget*>())
        if (auto* candidate = dynamic_cast<AdaptiveNavigationHost*>(widget)) navigation = candidate;
    require(workspace && navigation, "Dock hosts missing");
    auto* advanced = requireControl<QAbstractButton>(window, "workspaceAdvancedToggle");
    const bool previousCurves = requireControl<QToolButton>(window,"rendererSection.toneCurves")->isChecked();
    auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.profiles");
    require(workspace->isProfilesExpanded() && navigation->isPanelExpanded(), "Normal workspace must start docked");
    require(advanced->text()=="Show Tone Charts","Basic state has the wrong toggle label");
    advanced->click(); events();
    require(advanced->text()=="Hide Tone Charts"&&!window.findChild<QAbstractButton*>("workspaceRestorePanels"),"Advanced mode has a second button or wrong label");
    require(workspace->isAdvancedFocus() && !workspace->isProfilesExpanded() && !navigation->isPanelExpanded(),
        "Advanced toggle did not collapse both left panels");
    auto* toneSection = requireControl<QToolButton>(window, "rendererSection.toneMapping");
    auto* toneCurves = requireControl<QToolButton>(window, "rendererSection.toneCurves");
    auto* settingsScroll = workspace->findChild<QScrollArea*>("workspaceSettingsViewport");
    require(toneSection->isChecked() && toneCurves->isChecked(), "Advanced controls were not expanded");
    require(settingsScroll, "Advanced settings viewport is missing");
    QWidget* settingsViewport = settingsScroll->viewport();
    const QRect toneHeader(toneSection->mapTo(settingsViewport, QPoint()), toneSection->size());
    require(settingsViewport->rect().contains(toneHeader.center()),
        "Advanced focus did not bring the tone controls into view");
    requireControl<QAbstractButton>(window, "settingsRail.settingsNavigation.22")->click(); events();
    require(requireControl<QStackedWidget>(window, "settingsPages")->currentIndex() == 22,
        "Settings rail did not activate the original Display page action");
    window.selectPage(2); events();
    require(!navigation->isPanelExpanded(), "Page navigation changed the rail state");
    requireControl<QAbstractButton>(window, "settingsRailExpand")->click();
    requireControl<QAbstractButton>(window, "config.vprenderer.profiles.railExpand")->click(); events();
    requireControl<QAbstractButton>(window, "config.vprenderer.profiles.dockToggle")->click(); events();
    advanced->click(); events();
    require(navigation->isPanelExpanded() && !workspace->isProfilesExpanded(),
        "Leaving advanced focus overwrote a manual panel choice");
    require(advanced->text()=="Show Tone Charts"&&toneCurves->isChecked()==previousCurves,"Basic toggle did not restore the previous tone-controls view");
    advanced->click(); events();
    // Docking below needs a wide desktop, independently of the test platform's
    // maximized size. The dedicated window-state test covers maximization.
    window.showNormal(); window.resize(1920, 1080); events();
    requireControl<QAbstractButton>(window, "settingsRailExpand")->click(); events();
    require(workspace->isAdvancedFocus() && navigation->isPanelExpanded() && !workspace->isProfilesExpanded(),
        "Restore panels changed manual profile choice or hid advanced charts");
    auto* drawer = requireControl<QAbstractButton>(window, "config.vprenderer.profiles.drawerToggle");
    drawer->click(); events();
    require(profiles->isVisibleTo(&window), "Profile drawer did not expose original profile management");
    const QString images = qEnvironmentVariable("VP_RESPONSIVE_SCREENSHOTS");
    if (!images.isEmpty()) window.grab().save(images + "/profile-drawer.png");
    bool unexpectedModal = false;
    QTimer modalWatch;
    QObject::connect(&modalWatch, &QTimer::timeout, &window, [&unexpectedModal] {
        if (auto* modal = qobject_cast<QDialog*>(QApplication::activeModalWidget()))
        { unexpectedModal = true; modal->reject(); }
    });
    modalWatch.start(1000);
    const int oldCount = profiles->count();
    auto* menu = requireControl<QPushButton>(window, "rendererProfileMenu")->menu();
    for (auto* action : menu->actions())
        if (action->text() == "Duplicate selected") { action->trigger(); break; }
    events();
    require(!unexpectedModal && profiles->count() == oldCount + 1 && profiles->currentRow() >= 0,
        "Duplicating from the drawer lost its selection or produced an error");
    workspace->closeProfileDrawer(); events();
    drawer->click(); events();
    profiles->setCurrentRow(0);
    QMetaObject::invokeMethod(profiles, "itemClicked", Qt::DirectConnection,
        Q_ARG(QListWidgetItem*, profiles->item(0)));
    events();
    require(profiles->currentRow() == 0 && !profiles->isVisibleTo(&window),
        "Profile selection did not close the temporary drawer");
    drawer->click(); events();
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(profiles, &escape); events();
    require(!profiles->isVisibleTo(&window), "Escape did not close the profile drawer");
    drawer->click(); events();
    requireControl<QAbstractButton>(window, "config.vprenderer.profiles.drawerPin")->click(); events();
    require(workspace->isProfilesExpanded(), "Pin did not dock the profile panel");
    requireControl<QAbstractButton>(window, "config.vprenderer.profiles.dockToggle")->click(); events();
    drawer->click(); events();
    QMouseEvent outside(QEvent::MouseButtonPress, QPointF(2, 2), QPointF(window.mapToGlobal(QPoint(2, 2))),
        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &outside); events();
    require(!profiles->isVisibleTo(&window), "Outside click did not close the profile drawer");
    window.resize(760, 540); events();
    drawer->click(); events();
    auto* frame = workspace->findChild<QFrame*>("profileDrawer");
    auto* viewport = workspace->findChild<QScrollArea*>("profileDrawerViewport");
    require(frame && viewport && frame->isVisibleTo(&window), "Small-window drawer missing");
    require(window.rect().contains(QRect(frame->mapTo(&window, QPoint()), frame->size())),
        "Small-window drawer extends outside the window");
    require(viewport->horizontalScrollBar()->maximum() == 0, "Small-window drawer overflows horizontally");
    for (auto* parent = workspace->parentWidget(); parent; parent = parent->parentWidget())
        if (auto* outer = qobject_cast<QScrollArea*>(parent))
            require(QRect(outer->viewport()->mapToGlobal(QPoint()), outer->viewport()->size()).contains(
                QRect(frame->mapToGlobal(QPoint()), frame->size())),
                "Profile drawer extends beyond the visible page viewport");
    if (!images.isEmpty()) window.grab().save(images + "/profile-drawer-760.png");
    viewport->verticalScrollBar()->setValue(viewport->verticalScrollBar()->maximum()); events();
    require(workspace->property("profileDrawerOpen").toBool(), "Internal drawer scrolling dismissed it");
    for (auto* parent = workspace->parentWidget(); parent; parent = parent->parentWidget())
        if (auto* outer = qobject_cast<QScrollArea*>(parent))
        {
            auto* bar = outer->verticalScrollBar();
            if (bar->maximum() == 0) continue;
            bar->setValue(bar->value() == 0 ? bar->maximum() : 0); events();
            require(!workspace->property("profileDrawerOpen").toBool(), "Outer scrolling left a detached drawer open");
            drawer->click(); events();
            require(QRect(outer->viewport()->mapToGlobal(QPoint()), outer->viewport()->size()).contains(
                QRect(frame->mapToGlobal(QPoint()), frame->size())),
                "Reopened drawer ignores the scrolled page viewport");
            break;
        }
    workspace->closeProfileDrawer(); events();
    require(readBytes(path) == originalBytes, "Docking or drawer management wrote the configuration");
}
void testAdvancedToneMappingMaximizesAndRestoresWindow()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    const QByteArray original = readBytes(path);
    ConfigEditorWindow window(path, 0, true);
    window.show(); window.selectPage(2);
    auto events = [] { for (int n = 0; n < 6; ++n) QApplication::processEvents(); };
    events();
    auto* advanced = requireControl<QAbstractButton>(window, "workspaceAdvancedToggle");
    auto* edit = requireControl<QLineEdit>(window, "config.vprenderer.shortcut");
    edit->setText("Ctrl+Alt+F9");
    for (const QSize size : { QSize(1040, 700), QSize(1280, 800) })
    {
        window.showNormal(); window.resize(size); window.move(37, 53); events();
        const QRect previous = window.geometry();
        advanced->click(); events();
        require(window.isMaximized() && !window.isFullScreen(),
            "Advanced tone mapping must maximize the ordinary window");
        require(advanced->text() == "Hide Tone Charts", "Maximized mode lost the Basic toggle");
        advanced->click(); events();
        require(!window.isMaximized() && !window.isFullScreen() && window.geometry() == previous,
            "Basic did not restore the size and position from before this Advanced click");
        require(edit->text() == "Ctrl+Alt+F9", "Window restoration discarded an unsaved edit");
    }
    window.showMaximized(); events();
    const QRect normal = window.normalGeometry();
    advanced->click(); events();
    advanced->click(); events();
    require(window.isMaximized() && !window.isFullScreen() && window.normalGeometry() == normal,
        "An already maximized window did not retain its prior maximized state and restore geometry");
    window.showNormal(); events();
    const QRect beforeCancel = window.geometry();
    advanced->click(); events();
    requireControl<QPushButton>(window, "cancelConfiguration")->click(); events();
    require(!window.isVisible() && !window.isMaximized(),
        "Cancel exposed or left a rebuilt Basic editor maximized");
    window.show(); events();
    require(window.geometry() == beforeCancel &&
        !requireControl<QAbstractButton>(window, "workspaceAdvancedToggle")->isChecked(),
        "Rebuilding Basic after Cancel lost the previous window placement");
    require(readBytes(path) == original, "Window state changes wrote the configuration");
}

void testMigrationNoticeOnlyForPendingMigration()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create migration fixture");
    file.write("[vprenderer.Default]\nquality: high\ntone_mapping: spline\n[vprenderer.Child]\nshortcut: Ctrl+2\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    window.show(); window.selectPage(2); QApplication::processEvents();
    auto* notice = requireControl<QLabel>(window, "rendererNoInheritanceNote");
    require(notice->isVisibleTo(&window), "Initial migration notice missing");
    save(window); QApplication::processEvents();
    require(notice->isHidden(), "Migration notice remains after successful save");
    requireControl<QLineEdit>(window, "config.vprenderer.shortcut")->setText("Ctrl+3");
    QApplication::processEvents();
    require(notice->isHidden(), "Ordinary edit repeats acknowledged migration notice");
    ConfigEditorWindow reopened(path, 0, true);
    reopened.show(); reopened.selectPage(2); QApplication::processEvents();
    require(requireControl<QLabel>(reopened, "rendererNoInheritanceNote")->isHidden(),
        "Saved migration warns again on next start");
}

void testDpiKeyboardAndAccessibilityBehavior()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.show();
    window.resize(1040, 700);
    QCoreApplication::processEvents();

    require(window.minimumWidth() == 760 && window.minimumHeight() == 540,
        "Minimum window size no longer preserves the usable dashboard layout");
    QStackedWidget* pages = requireControl<QStackedWidget>(window,
        QStringLiteral("settingsPages"));
    require(pages->currentIndex() == 0, "General was not the initial page");

    QShortcut* next = shortcutFor(window, QKeySequence(QStringLiteral("Ctrl+Tab")));
    QShortcut* previous = shortcutFor(window, QKeySequence(QStringLiteral("Ctrl+Shift+Tab")));
    QShortcut* saveKey = shortcutFor(window, QKeySequence::Save);
    require(next && previous && saveKey, "Required keyboard shortcuts are missing");
    QMetaObject::invokeMethod(next, "activated", Qt::DirectConnection);
    require(pages->currentIndex() == 1, "Ctrl+Tab did not select the next settings page");
    QMetaObject::invokeMethod(previous, "activated", Qt::DirectConnection);
    require(pages->currentIndex() == 0, "Ctrl+Shift+Tab did not select the previous settings page");

    QComboBox* capture = requireControl<QComboBox>(window,
        QStringLiteral("config.general.capture_device"));
    require((capture->focusPolicy() & Qt::TabFocus) != 0,
        "A primary field cannot receive keyboard focus");
    require(!accessibleName(capture).isEmpty(),
        "Capture device field has no accessible name");
    require(!accessibleName(requireControl<QLabel>(window,
        QStringLiteral("configurationStatus"))).isEmpty(),
        "Configuration status has no accessible name");

    window.selectPage(1);
    QCoreApplication::processEvents();
    QListWidget* queueProfiles = requireControl<QListWidget>(window,
        QStringLiteral("config.queue.profiles"));
    require(!accessibleName(queueProfiles).isEmpty(),
        "Queue profile list has no accessible name");
    QSplitter* queueSplitter = nullptr;
    for (QSplitter* splitter : window.findChildren<QSplitter*>())
        if (splitter->isVisible()) { queueSplitter = splitter; break; }
    require(queueSplitter && queueSplitter->orientation() == Qt::Horizontal,
        "Profile layout did not remain side-by-side at the supported minimum size");

    window.resize(1120, 760);
    QCoreApplication::processEvents();
    require(queueSplitter->orientation() == Qt::Horizontal,
        "Profile layout did not return to side-by-side at normal width");

    for (int page = 0; page < pages->count(); ++page)
    {
        window.selectPage(page);
        QCoreApplication::processEvents();
        for (QWidget* control : pages->currentWidget()->findChildren<QWidget*>())
        {
            if (!control->isVisibleTo(&window) || !control->isEnabled() ||
                (control->focusPolicy() & Qt::TabFocus) == 0 ||
                !control->objectName().startsWith(QStringLiteral("config.")))
                continue;
            if (accessibleName(control).isEmpty())
                throw std::runtime_error(QStringLiteral("Focusable control has no accessible name: %1")
                    .arg(control->objectName()).toStdString());
        }
    }
}

void testPrimaryDiscoverySelectorsOpenOnFieldClick()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    window.show();
    window.selectPage(0);
    QCoreApplication::processEvents();

    for (const QString& name : {
        QStringLiteral("config.general.capture_device"),
        QStringLiteral("config.general.renderer") })
    {
        QComboBox* selector = requireControl<QComboBox>(window, name);
        require(!selector->isEditable(),
            "A discovery selector still behaves like a text editor");
        require(selector->lineEdit() == nullptr,
            "A discovery selector still owns an embedded text editor");
        require(selector->isVisibleTo(&window) && selector->isEnabled(),
            "A discovery selector is not available for direct interaction");

        const QPoint point = selector->rect().center();
        const QPoint globalPoint = selector->mapToGlobal(point);
        const ULONGLONG started = GetTickCount64();
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(point),
            QPointF(globalPoint), Qt::LeftButton, Qt::LeftButton,
            Qt::NoModifier);
        QApplication::sendEvent(selector, &press);
        QCoreApplication::processEvents();
        QWidget* popup = selector->view()->window();
        const ULONGLONG elapsed = GetTickCount64() - started;
        require(popup && popup->isVisible(),
            "Clicking the discovery selector field did not open its popup");
        require(elapsed < 250,
            "Discovery selector popup did not open promptly");
        selector->hidePopup();
        QCoreApplication::processEvents();
    }
}

void testOrdinaryEditsDoNotRequireDiskValidation()
{
    QTemporaryDir directory;
    require(directory.isValid(), "Cannot create validation test directory");
    const QString candidateDirectory =
        directory.filePath(QStringLiteral("removed-before-edit"));
    require(QDir().mkpath(candidateDirectory),
        "Cannot create validation candidate directory");
    const QString path = candidateDirectory +
        QStringLiteral("/VideoProcessor.cfg");
    require(QFile::copy(repositoryPath(QStringLiteral(
        "test-fixtures/deployed-VideoProcessor-20260807-current.cfg")), path),
        "Cannot copy validation candidate fixture");

    ConfigEditorWindow window(path, 0, true);
    const QString parked = directory.filePath(QStringLiteral("parked.cfg"));
    require(QFile::rename(path, parked) &&
        QDir().rmdir(candidateDirectory),
        "Cannot remove the candidate directory after loading");

    QCheckBox* fullscreen = requireControl<QCheckBox>(window,
        QStringLiteral("config.general.fullscreen"));
    fullscreen->setChecked(!fullscreen->isChecked());
    QCoreApplication::processEvents();
    require(requireControl<QPushButton>(window,
        QStringLiteral("applyConfiguration"))->isEnabled(),
        "An ordinary edit synchronously required a disk validation copy");
    require(!requireControl<QLabel>(window,
        QStringLiteral("configurationStatus"))->text().contains(
            QStringLiteral("validation copy"), Qt::CaseInsensitive),
        "Interactive validation attempted disk-backed core validation");
}

void testWarmRevealPathGrantsForegroundPermission()
{
    const QByteArray source = readBytes(repositoryPath(QStringLiteral(
        "src/VideoProcessor-GUI/VideoProcessorDlg.cpp")));
    const qsizetype functionStart = source.indexOf(
        "bool SignalConfigurationEditorReveal(DWORD processId)");
    const qsizetype functionEnd = source.indexOf(
        "bool SendConfigurationEditorRevealOnce", functionStart);
    require(functionStart >= 0 && functionEnd > functionStart,
        "Cannot locate the stable Config reveal path");
    const QByteArray revealPath = source.mid(functionStart,
        functionEnd - functionStart);
    const qsizetype grant = revealPath.indexOf(
        "AllowSetForegroundWindow(processId)");
    const qsizetype signal = revealPath.indexOf("SetEvent(eventHandle)");
    require(grant >= 0 && signal > grant,
        "Warm Config reveal does not grant foreground permission before signaling");
}

void testNativeOwnerPreservesQtInputAndPopupAssociation()
{
    if (QGuiApplication::platformName().compare(
        QStringLiteral("windows"), Qt::CaseInsensitive) != 0)
        return;

    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"VP test owner",
        WS_OVERLAPPEDWINDOW, 0, 0, 320, 200, nullptr, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    require(owner != nullptr, "Cannot create native VP owner fixture");
    testAdvertisedEditor = nullptr;
    testOwnerOriginalProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        owner, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(testOwnerProcedure)));
    require(testOwnerOriginalProcedure != nullptr,
        "Cannot install native VP owner association fixture");
    ShowWindow(owner, SW_SHOWNOACTIVATE);
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, reinterpret_cast<quintptr>(owner), true);
    window.reveal();
    QCoreApplication::processEvents();

    HWND editor = reinterpret_cast<HWND>(window.effectiveWinId());
    const HWND actualOwner = GetWindow(editor, GW_OWNER);
    if (actualOwner != nullptr)
        throw std::runtime_error(QStringLiteral(
            "Config editor unexpectedly acquired a native owner: editor=%1 expected=%2 actual=%3")
            .arg(reinterpret_cast<quintptr>(editor), 0, 16)
            .arg(static_cast<quintptr>(0), 0, 16)
            .arg(reinterpret_cast<quintptr>(actualOwner), 0, 16)
            .toStdString());
    require((GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
        "Explicit reveal did not apply scoped topmost above fullscreen");
    require(appearsAbove(editor, owner),
        "Visible VP-associated Config was not above its video owner fixture");
	HWND competingTopmost = CreateWindowExW(
		WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"VP fullscreen cover fixture",
		WS_POPUP, 0, 0, 320, 200, nullptr, nullptr,
		GetModuleHandleW(nullptr), nullptr);
	require(competingTopmost != nullptr,
		"Cannot create competing topmost renderer fixture");
	ShowWindow(competingTopmost, SW_SHOWNOACTIVATE);
	SetWindowPos(competingTopmost, HWND_TOPMOST, 0, 0, 0, 0,
		SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
	require(appearsAbove(competingTopmost, editor),
		"Competing topmost fixture did not cover Config before the retry");
	window.reveal();
	QCoreApplication::processEvents();
	require(appearsAbove(editor, competingTopmost),
		"Repeated explicit reveal did not force Config back to the top");
	DestroyWindow(competingTopmost);
    require(testAdvertisedEditor == editor,
        "Config editor did not advertise its current native top-level HWND");

    QLineEdit* shortcut = requireControl<QLineEdit>(window,
        QStringLiteral("config.shortcuts.fullscreen_toggle"));
    shortcut->setFocus();
    shortcut->selectAll();
    QKeyEvent keyPress(QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier,
        QStringLiteral("z"));
    QApplication::sendEvent(shortcut, &keyPress);
    require(shortcut->text() == QStringLiteral("z"),
        "Native association interfered with normal Qt edit keyboard input");

    QComboBox* renderer = requireControl<QComboBox>(window,
        QStringLiteral("config.general.video_conversion"));
    for (QWidget* ancestor = renderer->parentWidget(); ancestor;
        ancestor = ancestor->parentWidget())
    {
        if (auto* scrollArea = qobject_cast<QScrollArea*>(ancestor))
        {
            scrollArea->ensureWidgetVisible(renderer);
            break;
        }
    }
    QCoreApplication::processEvents();
    require(renderer->isVisibleTo(&window),
        "Real Video conversion dropdown is not visible in Config");
    SetForegroundWindow(editor);
    window.raise();
    window.activateWindow();
    renderer->setFocus();
    QCoreApplication::processEvents();
    SetForegroundWindow(editor);
    QCoreApplication::processEvents();
    renderer->showPopup();
    const ULONGLONG openDeadline = GetTickCount64() + 500;
    while (!renderer->view()->window()->isVisible() &&
        GetTickCount64() < openDeadline)
    {
        QCoreApplication::processEvents();
        Sleep(10);
    }
    QWidget* popup = renderer->view()->window();
    require(popup != nullptr,
        "Native association did not preserve the Qt combo popup window");
    require(popup->isVisible(), "Renderer popup did not open for lease test");
    const ULONGLONG popupDeadline = GetTickCount64() + 1100;
    while (GetTickCount64() < popupDeadline)
    {
        QCoreApplication::processEvents();
        Sleep(20);
    }
    const HWND popupWindow = reinterpret_cast<HWND>(popup->effectiveWinId());
    require(popup->isVisible() && popupWindow && IsWindow(popupWindow),
        "Natural owner chain did not preserve the native combo popup");
    require(renderer->count() > 1,
        "Video conversion dropdown has no alternate mouse choice");
    const int previousRenderer = renderer->currentIndex();
    const int selectedRenderer = previousRenderer == 0 ? 1 : 0;
    const QModelIndex selectedIndex = renderer->model()->index(selectedRenderer,
        renderer->modelColumn(), renderer->rootModelIndex());
    const QPoint clickPoint = renderer->view()->visualRect(selectedIndex).center();
    QWidget* viewport = renderer->view()->viewport();
    const HWND viewportWindow = reinterpret_cast<HWND>(viewport->winId());
    SendMessageW(viewportWindow, WM_MOUSEMOVE, 0,
        MAKELPARAM(clickPoint.x(), clickPoint.y()));
    SendMessageW(viewportWindow, WM_LBUTTONDOWN, MK_LBUTTON,
        MAKELPARAM(clickPoint.x(), clickPoint.y()));
    SendMessageW(viewportWindow, WM_LBUTTONUP, 0,
        MAKELPARAM(clickPoint.x(), clickPoint.y()));
    QCoreApplication::processEvents();
    require(renderer->currentIndex() == selectedRenderer && !popup->isVisible(),
        "Mouse click could not select and close the real Video conversion dropdown");
    require((GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
        "Main editor lost scoped topmost during popup selection");

    QComboBox* hdrColorspace = requireControl<QComboBox>(window,
        QStringLiteral("config.general.hdr_colorspace"));
    require(hdrColorspace->isVisibleTo(&window),
        "Real HDR color space dropdown was not accessible after mouse selection");
    hdrColorspace->setFocus();
    QKeyEvent openPopup(QEvent::KeyPress, Qt::Key_Down, Qt::AltModifier);
    QApplication::sendEvent(hdrColorspace, &openPopup);
    QCoreApplication::processEvents();
    QWidget* hdrPopup = hdrColorspace->view()->window();
    require(hdrPopup && hdrPopup->isVisible(),
        "Keyboard could not open the real HDR color space dropdown");
    QKeyEvent navigatePopup(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QApplication::sendEvent(hdrColorspace->view(), &navigatePopup);
    QKeyEvent escapePopup(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(hdrColorspace->view(), &escapePopup);
    QCoreApplication::processEvents();
    require(!hdrPopup->isVisible(),
        "Keyboard Escape did not close the real HDR color space dropdown normally");
    renderer->showPopup();
    QCoreApplication::processEvents();
    require(popup->isVisible(), "Renderer popup did not reopen for activation cleanup");
    const UINT activationMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.Activate.v1");
    DWORD_PTR acknowledged = 0;
    require(SendMessageTimeoutW(editor, activationMessage,
        GetCurrentProcessId(), reinterpret_cast<LPARAM>(owner),
        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &acknowledged) &&
        acknowledged == 1,
        "Activation was not acknowledged before queuing reveal");
    QCoreApplication::processEvents();
    require(window.isVisible() && !popup->isVisible(),
        "Queued activation did not close the stale combo popup and reveal");

    window.hide();
    require((GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0 &&
        GetWindow(editor, GW_OWNER) == nullptr,
        "Hiding Config did not clear its native owner and normal z-order state");
    acknowledged = 0;
    require(SendMessageTimeoutW(editor, activationMessage,
        GetCurrentProcessId(), reinterpret_cast<LPARAM>(owner),
        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &acknowledged) &&
        acknowledged == 1 && !window.isVisible(),
        "Repeated activation did not acknowledge before deferred reveal");
    QCoreApplication::processEvents();
    require(window.isVisible(), "Deferred repeated activation did not reveal the editor");
    window.close();
    require(!window.isVisible() &&
        (GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0,
        "Closing Config did not remove its temporary topmost state");
    window.reveal();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    editor = reinterpret_cast<HWND>(window.effectiveWinId());
    require(window.isVisible() &&
        (GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
        "Explicit reveal did not restore scoped topmost state");

    // Force qwindows to destroy and recreate the native top level. VP must be
    // told the effective replacement HWND before the next activation.
    window.hide();
    window.setWindowFlag(Qt::Tool, true);
    window.show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    editor = reinterpret_cast<HWND>(window.effectiveWinId());
    require(editor && IsWindow(editor) && testAdvertisedEditor == editor,
        "WinId recreation did not publish the replacement editor HWND");
    acknowledged = 0;
    require(SendMessageTimeoutW(testAdvertisedEditor, activationMessage,
        GetCurrentProcessId(), reinterpret_cast<LPARAM>(owner),
        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &acknowledged) &&
        acknowledged == 1,
        "Activation through the advertised replacement HWND was not acknowledged");
    QCoreApplication::processEvents();
    require(window.isVisible(),
        "Activation through the advertised replacement HWND did not reveal");
    shortcut->setFocus();
    shortcut->selectAll();
    QKeyEvent secondKeyPress(QEvent::KeyPress, Qt::Key_Y, Qt::NoModifier,
        QStringLiteral("y"));
    QApplication::sendEvent(shortcut, &secondKeyPress);
    require(shortcut->text() == QStringLiteral("y"),
        "Repeated activation interfered with normal Qt keyboard focus");

    HWND replacementHost = CreateWindowExW(WS_EX_TOOLWINDOW,
        L"STATIC", L"replacement VP fullscreen host", WS_OVERLAPPEDWINDOW,
        0, 0, 320, 200, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    require(replacementHost != nullptr, "Cannot create replacement video host fixture");
    ShowWindow(replacementHost, SW_SHOWNOACTIVATE);
    acknowledged = 0;
    require(SendMessageTimeoutW(editor, activationMessage,
        GetCurrentProcessId(), reinterpret_cast<LPARAM>(replacementHost),
        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &acknowledged) && acknowledged == 1,
        "Config did not acknowledge replacement VP host association");
    QCoreApplication::processEvents();
    editor = reinterpret_cast<HWND>(window.effectiveWinId());
    const UINT targetMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.PresentationTarget.v1");
    DWORD_PTR targetAcknowledged = 0;
    require(SendMessageTimeoutW(editor, targetMessage, GetCurrentProcessId(),
        reinterpret_cast<LPARAM>(replacementHost),
        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &targetAcknowledged) &&
        targetAcknowledged == 1,
        "Replacement presentation target was not accepted");
	const UINT targetMessageV2 = RegisterWindowMessageW(
		L"VideoProcessor.ConfigEditor.PresentationTarget.v2");
	const UINT acknowledgementEndpointMessage = RegisterWindowMessageW(
		L"VideoProcessor.ConfigEditor.PresentationTargetAckEndpoint.v1");
	constexpr uint32_t targetSequence = 0x141;
	testPresentationTargetAcknowledgementSequence = 0;
	testPresentationTargetAcknowledgementEditor = nullptr;
	require(PostMessageW(editor, acknowledgementEndpointMessage,
		static_cast<WPARAM>(GetCurrentProcessId()),
		reinterpret_cast<LPARAM>(owner)),
		"Could not queue asynchronous presentation-target acknowledgement endpoint");
	require(PostMessageW(editor, targetMessageV2,
		(static_cast<WPARAM>(targetSequence) << 32) |
			static_cast<WPARAM>(GetCurrentProcessId()),
		reinterpret_cast<LPARAM>(replacementHost)),
		"Could not queue asynchronous presentation-target v2 update");
	QEventLoop acknowledgementLoop;
	QTimer acknowledgementPoll;
	QObject::connect(&acknowledgementPoll, &QTimer::timeout,
		&acknowledgementLoop, [&acknowledgementLoop, targetSequence]
		{
			if (testPresentationTargetAcknowledgementSequence == targetSequence)
				acknowledgementLoop.quit();
		});
	QTimer::singleShot(1000, &acknowledgementLoop, &QEventLoop::quit);
	acknowledgementPoll.start(10);
	acknowledgementLoop.exec();
	require(testPresentationTargetAcknowledgementSequence == targetSequence &&
		testPresentationTargetAcknowledgementEditor == editor,
		"Presentation-target v2 update did not asynchronously acknowledge the current Config HWND");
    QCoreApplication::processEvents();
    require(GetWindow(editor, GW_OWNER) == nullptr &&
        (GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
        "Config did not remain independently topmost after host replacement");
    SetWindowPos(replacementHost, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	window.reveal();
    QCoreApplication::processEvents();
    require(appearsAbove(editor, replacementHost),
		"Explicit reveal did not restore Config above the video host");
	const UINT reassertMessage = RegisterWindowMessageW(
		L"VideoProcessor.ConfigEditor.Reassert.v1");
	const BOOL foregroundChanged = SetForegroundWindow(owner);
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
	require((GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
        "External foreground unexpectedly removed visible Config topmost state");
	if (foregroundChanged)
		require(GetForegroundWindow() == owner,
			"Windows accepted the foreground change but Config immediately stole it back");

    // Renderer/host lifecycle traffic may reassert z-order while Config is
    // visible, but it must not steal foreground from the user's current app.
    PostMessageW(editor, reassertMessage, GetCurrentProcessId(),
        reinterpret_cast<LPARAM>(replacementHost));
    Sleep(100);
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
	require((GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
        "Lifecycle reassert stole foreground or removed visible Config topmost state");
	if (foregroundChanged)
		require(GetForegroundWindow() == owner,
			"Lifecycle reassert stole an established external foreground");

    window.reveal();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    editor = reinterpret_cast<HWND>(window.effectiveWinId());
    require((GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
        "Explicit reveal did not reapply scoped topmost after a gated lifecycle reassert");
    window.hide();
    QCoreApplication::processEvents();
    require((GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0,
        "Hiding Config after explicit reveal did not remove scoped topmost state");
    DestroyWindow(replacementHost);
    Sleep(250);
    QCoreApplication::processEvents();
    require((GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0,
        "Destroyed VP owner left Config in the topmost band");
    window.hide();
    SetWindowLongPtrW(owner, GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(testOwnerOriginalProcedure));
    testOwnerOriginalProcedure = nullptr;
    testAdvertisedEditor = nullptr;
	testPresentationTargetAcknowledgementSequence = 0;
	testPresentationTargetAcknowledgementEditor = nullptr;
    DestroyWindow(owner);
}

void testRealConfigurationDropdownRemainsClickable()
{
    const bool nativeWindows = QGuiApplication::platformName().compare(
        QStringLiteral("windows"), Qt::CaseInsensitive) == 0;
    HWND owner = nativeWindows ? CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
        L"VP dropdown owner", WS_OVERLAPPEDWINDOW, 0, 0, 320, 200,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr) : nullptr;
    require(!nativeWindows || owner != nullptr,
        "Cannot create dropdown owner fixture");
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, reinterpret_cast<quintptr>(owner), true);
    window.show();
    QCoreApplication::processEvents();

    QComboBox* conversion = requireControl<QComboBox>(window,
        QStringLiteral("config.general.video_conversion"));
    for (QWidget* ancestor = conversion->parentWidget(); ancestor;
        ancestor = ancestor->parentWidget())
    {
        if (auto* scrollArea = qobject_cast<QScrollArea*>(ancestor))
        {
            scrollArea->ensureWidgetVisible(conversion);
            break;
        }
    }
    QCoreApplication::processEvents();
    require(conversion->isVisibleTo(&window) && conversion->count() > 1,
        "Real Video conversion dropdown is unavailable");
    conversion->showPopup();
    QCoreApplication::processEvents();
    QWidget* conversionPopup = conversion->view()->window();
    require(conversionPopup && conversionPopup->isVisible(),
        "Real Video conversion dropdown did not open");
	HWND firstPresentationTarget = nullptr;
	HWND secondPresentationTarget = nullptr;
	if (nativeWindows)
	{
		firstPresentationTarget = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
			L"VP transient renderer one", WS_OVERLAPPEDWINDOW, 0, 0, 320, 200,
			nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
		secondPresentationTarget = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
			L"VP transient renderer two", WS_OVERLAPPEDWINDOW, 0, 0, 320, 200,
			nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
		require(firstPresentationTarget && secondPresentationTarget,
			"Cannot create transient renderer fixtures");
		const UINT targetMessage = RegisterWindowMessageW(
			L"VideoProcessor.ConfigEditor.PresentationTarget.v1");
		for (const HWND target : { firstPresentationTarget,
			secondPresentationTarget })
		{
			DWORD_PTR acknowledged = 0;
			require(SendMessageTimeoutW(
				reinterpret_cast<HWND>(window.effectiveWinId()), targetMessage,
				GetCurrentProcessId(), reinterpret_cast<LPARAM>(target),
				SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &acknowledged) &&
				acknowledged == 1,
				"Transient renderer target change was not acknowledged");
			QCoreApplication::processEvents();
			require(conversionPopup->isVisible(),
				"Renderer target change closed an active Config dropdown");
			require(GetWindow(reinterpret_cast<HWND>(window.effectiveWinId()),
				GW_OWNER) == nullptr,
				"Renderer target change assigned Config a native owner");
		}
	}
    const ULONGLONG openUntil = GetTickCount64() + 1100;
    while (GetTickCount64() < openUntil)
    {
        QCoreApplication::processEvents();
        Sleep(20);
    }
    require(conversionPopup->isVisible(),
        "Real Video conversion dropdown could not remain open");

    const int original = conversion->currentIndex();
    const int alternate = original == 0 ? 1 : 0;
    const QModelIndex alternateIndex = conversion->model()->index(alternate,
        conversion->modelColumn(), conversion->rootModelIndex());
    const QPoint point = conversion->view()->visualRect(alternateIndex).center();
    QWidget* conversionViewport = conversion->view()->viewport();
    if (nativeWindows)
    {
        const HWND viewport = reinterpret_cast<HWND>(conversionViewport->winId());
        SendMessageW(viewport, WM_MOUSEMOVE, 0, MAKELPARAM(point.x(), point.y()));
        SendMessageW(viewport, WM_LBUTTONDOWN, MK_LBUTTON,
            MAKELPARAM(point.x(), point.y()));
        SendMessageW(viewport, WM_LBUTTONUP, 0, MAKELPARAM(point.x(), point.y()));
    }
    else
    {
        const QPoint globalPoint = conversionViewport->mapToGlobal(point);
        QMouseEvent move(QEvent::MouseMove, QPointF(point), QPointF(globalPoint),
            Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(conversionViewport, &move);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(point),
            QPointF(globalPoint), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(conversionViewport, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(point),
            QPointF(globalPoint), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(conversionViewport, &release);
    }
    QCoreApplication::processEvents();
    require(conversion->currentIndex() == alternate &&
        !conversionPopup->isVisible(),
        "A native mouse click could not select the real Video conversion dropdown");

    QComboBox* hdr = requireControl<QComboBox>(window,
        QStringLiteral("config.general.hdr_colorspace"));
    QKeyEvent openHdr(QEvent::KeyPress, Qt::Key_Down, Qt::AltModifier);
    QApplication::sendEvent(hdr, &openHdr);
    QCoreApplication::processEvents();
    QWidget* hdrPopup = hdr->view()->window();
    require(hdrPopup && hdrPopup->isVisible(),
        "Real HDR color space dropdown was inaccessible after mouse selection");
    QKeyEvent navigateHdr(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QApplication::sendEvent(hdr->view(), &navigateHdr);
    QKeyEvent closeHdr(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(hdr->view(), &closeHdr);
    QCoreApplication::processEvents();
    require(!hdrPopup->isVisible(),
        "Real HDR color space dropdown did not close normally");

    QComboBox* container = requireControl<QComboBox>(window,
        QStringLiteral("config.general.container_colorspace"));
    container->showPopup();
    QCoreApplication::processEvents();
    require(container->view()->window()->isVisible(),
        "A subsequent real dropdown was no longer accessible");
    container->hidePopup();
    window.close();
	if (firstPresentationTarget)
		DestroyWindow(firstPresentationTarget);
	if (secondPresentationTarget)
		DestroyWindow(secondPresentationTarget);
    if (owner)
        DestroyWindow(owner);
}

void testColdHiddenAssociationDeliversPendingReveal()
{
    if (QGuiApplication::platformName().compare(
        QStringLiteral("windows"), Qt::CaseInsensitive) != 0)
        return;

    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
        L"VP cold-start owner", WS_OVERLAPPEDWINDOW, 0, 0, 320, 200,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    require(owner != nullptr, "Cannot create cold-start VP owner fixture");
    testAdvertisedEditor = nullptr;
    testAssociationActivationAcknowledged = false;
    testActivateOnAssociation = true;
    testOwnerOriginalProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        owner, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(testOwnerProcedure)));
    require(testOwnerOriginalProcedure != nullptr,
        "Cannot install cold-start association fixture");
    ShowWindow(owner, SW_SHOWNOACTIVATE);

    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, reinterpret_cast<quintptr>(owner), true);
    for (int attempt = 0; attempt < 4; ++attempt)
        QCoreApplication::processEvents();
    HWND editor = reinterpret_cast<HWND>(window.effectiveWinId());
    require(editor && IsWindow(editor) && testAdvertisedEditor == editor,
        "Cold hidden editor did not advertise its first usable native HWND");
    require(testAssociationActivationAcknowledged && window.isVisible(),
        "Pending activation immediately after association was not acknowledged and revealed");

    // Model an older tray-close already queued when the newer runtime reveal
    // arrives. The newer reveal must remain the final visible state.
    window.hide();
    QCoreApplication::postEvent(&window, new QCloseEvent());
    const UINT activationMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.Activate.v1");
    DWORD_PTR acknowledged = 0;
    require(SendMessageTimeoutW(editor, activationMessage,
        GetCurrentProcessId(), reinterpret_cast<LPARAM>(owner),
        SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &acknowledged) &&
        acknowledged == 1 && !window.isVisible(),
        "New reveal did not acknowledge before superseding queued close");
    QCoreApplication::processEvents();
    require(window.isVisible(),
        "An older queued close hid the editor after a successful reveal");

    window.hide();
    SetWindowLongPtrW(owner, GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(testOwnerOriginalProcedure));
    testOwnerOriginalProcedure = nullptr;
    testAdvertisedEditor = nullptr;
    testActivateOnAssociation = false;
    DestroyWindow(owner);
}

void testStableRevealEndpointSurvivesHiddenQtWindow()
{
	if (QGuiApplication::platformName().compare(
		QStringLiteral("windows"), Qt::CaseInsensitive) != 0)
		return;

	HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
		L"VP stable reveal owner", WS_OVERLAPPEDWINDOW, 0, 0, 320, 200,
		nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
	require(owner != nullptr, "Cannot create stable reveal owner fixture");
	QTemporaryDir directory;
	ConfigEditorWindow window(copyFixture(directory),
		reinterpret_cast<quintptr>(owner), true);
	window.show();
	QCoreApplication::processEvents();
	window.hide();
	QCoreApplication::processEvents();
	require(!window.isVisible(), "Config did not enter its hidden tray state");

	const std::wstring eventName =
		ConfigurationLiveApply::ConfigurationEditorRevealEventName(
			GetCurrentProcessId());
	HANDLE revealEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE,
		eventName.c_str());
	require(revealEvent != nullptr,
		"Stable Config reveal endpoint was not created");
	require(SetEvent(revealEvent) != FALSE,
		"Stable Config reveal endpoint could not be signaled");
	CloseHandle(revealEvent);
	const ULONGLONG deadline = GetTickCount64() + 1000;
	while (!window.isVisible() && GetTickCount64() < deadline)
	{
		QCoreApplication::processEvents();
		Sleep(5);
	}
	require(window.isVisible(),
		"Stable process endpoint did not reveal hidden Config");
	const HWND revealedEditor = reinterpret_cast<HWND>(window.effectiveWinId());
	const BOOL foregroundAccepted = SetForegroundWindow(revealedEditor);
	const ULONGLONG stabilityDeadline = GetTickCount64() + 3500;
	while (GetTickCount64() < stabilityDeadline)
	{
		QCoreApplication::processEvents();
		Sleep(10);
	}
	require(reinterpret_cast<HWND>(window.effectiveWinId()) == revealedEditor &&
		IsWindow(revealedEditor),
		"Config recreated its native HWND after a settled reveal");
	require((GetWindowLongPtrW(revealedEditor, GWL_EXSTYLE) &
		WS_EX_TOPMOST) != 0,
		"Config lost topmost placement after a settled reveal");
	if (foregroundAccepted)
	{
		const HWND foreground = GetForegroundWindow();
		DWORD foregroundProcess = 0;
		if (foreground) GetWindowThreadProcessId(foreground, &foregroundProcess);
		require(foreground == revealedEditor,
			QStringLiteral("Config lost foreground after reveal (foreground PID %1, test PID %2)")
				.arg(foregroundProcess).arg(GetCurrentProcessId()).toStdString().c_str());
	}
	window.hide();
	DestroyWindow(owner);
}

void testCrossThreadActivationHasNoReverseCallbackDeadlock()
{
    if (QGuiApplication::platformName().compare(
        QStringLiteral("windows"), Qt::CaseInsensitive) != 0)
        return;

    ReverseCallbackFixture fixture;
    std::thread ownerThread([&fixture]
    {
        const wchar_t* className = L"VP.ConfigEditor.ReverseCallbackTest";
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = reverseCallbackOwnerProcedure;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = className;
        RegisterClassW(&windowClass);
        HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, className,
            L"VP reverse-callback owner", WS_OVERLAPPEDWINDOW,
            0, 0, 320, 200, nullptr, nullptr, windowClass.hInstance, &fixture);
        fixture.owner.store(owner);
        if (!owner) return;
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    });

    const ULONGLONG ownerDeadline = GetTickCount64() + 2000;
    while (!fixture.owner.load() && GetTickCount64() < ownerDeadline)
        Sleep(1);
    const HWND owner = fixture.owner.load();
    bool advertisedCurrent = false;
    bool becameVisible = false;
    if (owner)
    {
        QTemporaryDir directory;
        const QString path = copyFixture(directory);
        ConfigEditorWindow window(path, reinterpret_cast<quintptr>(owner), true);
        const ULONGLONG activationDeadline = GetTickCount64() + 2000;
        while ((!fixture.activationReturned.load() || !window.isVisible()) &&
            GetTickCount64() < activationDeadline)
        {
            QCoreApplication::processEvents();
            Sleep(1);
        }
        advertisedCurrent = fixture.advertisedEditor.load() ==
            reinterpret_cast<HWND>(window.effectiveWinId());
        becameVisible = window.isVisible();
        window.hide();
        PostMessageW(owner, WM_CLOSE, 0, 0);
    }
    if (ownerThread.joinable()) ownerThread.join();

    require(owner != nullptr, "Cannot create reverse-callback owner thread fixture");
    require(fixture.activationReturned.load(),
        "Cross-thread Activate timed out in a reverse Association callback cycle");
    require(fixture.activationAcknowledged.load(),
        "Cross-thread Activate did not return ack=1");
    require(fixture.activationElapsedMs.load() < 250,
        "Cross-thread Activate did not acknowledge promptly");
    require(advertisedCurrent,
        "Cross-thread association did not advertise the current editor HWND");
    require(becameVisible,
        "Queued reveal did not make the cross-thread activated editor visible");
}

void testExternalForegroundLeavesConfigTopmost()
{
    if (QGuiApplication::platformName().compare(
        QStringLiteral("windows"), Qt::CaseInsensitive) != 0)
        return;

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW receiverClass{};
    receiverClass.lpfnWndProc = externalFixtureReceiverProcedure;
    receiverClass.hInstance = instance;
    receiverClass.lpszClassName = L"VP.ConfigTests.FixtureReceiver.v1";
    RegisterClassW(&receiverClass);
    ExternalZOrderFixture fixture;
    HWND receiver = CreateWindowExW(WS_EX_TOOLWINDOW,
        receiverClass.lpszClassName, L"fixture receiver", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, instance, &fixture);
    require(receiver != nullptr, "Cannot create external fixture receiver");

    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(executable) +
        L"\" --zorder-helper " +
        std::to_wstring(reinterpret_cast<quintptr>(receiver));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const bool launched = CreateProcessW(nullptr, command.data(), nullptr,
        nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    bool popupKeptForeground = false;
    bool externalForegroundKeepsConfigTopmost = false;
    bool hostUnchanged = false;
    bool editorAboveReactivatedHost = false;
    bool spoofedTargetRejected = false;
    bool targetPlacementValid = false;
    bool independentOwnerPreserved = false;
    bool targetMainIsScoped = false;
    bool manualMovePreserved = false;
    bool repeatRevealClamped = false;
    if (launched)
    {
        const ULONGLONG readyDeadline = GetTickCount64() + 3000;
        while ((!fixture.owner || !fixture.host) && GetTickCount64() < readyDeadline)
        {
            QCoreApplication::processEvents();
            Sleep(1);
        }
        if (fixture.owner && fixture.host)
        {
            RECT hostBefore{};
            GetWindowRect(fixture.host, &hostBefore);
            const LONG_PTR styleBefore = GetWindowLongPtrW(fixture.host, GWL_STYLE);
            const LONG_PTR exStyleBefore = GetWindowLongPtrW(fixture.host, GWL_EXSTYLE);
            QTemporaryDir directory;
            ConfigEditorWindow window(copyFixture(directory),
                reinterpret_cast<quintptr>(fixture.owner), true);
            HWND editor = reinterpret_cast<HWND>(window.effectiveWinId());
            static const UINT targetMessage = RegisterWindowMessageW(
                L"VideoProcessor.ConfigEditor.PresentationTarget.v1");
            DWORD_PTR targetAck = 1;
            spoofedTargetRejected = SendMessageTimeoutW(editor, targetMessage,
                GetCurrentProcessId(), reinterpret_cast<LPARAM>(fixture.host),
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &targetAck) && targetAck == 0;
            targetAck = 0;
            require(SendMessageTimeoutW(editor, targetMessage,
                process.dwProcessId, reinterpret_cast<LPARAM>(fixture.host),
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &targetAck) && targetAck == 1,
                "Valid presentation target handoff was not acknowledged");
            RECT hiddenFrame{};
            GetWindowRect(editor, &hiddenFrame);
            const int preservedWidth = hiddenFrame.right - hiddenFrame.left;
            const int preservedHeight = hiddenFrame.bottom - hiddenFrame.top;
            window.reveal();
            QCoreApplication::processEvents();
            QCoreApplication::processEvents();
            editor = reinterpret_cast<HWND>(window.effectiveWinId());
            RECT placedFrame{};
            GetWindowRect(editor, &placedFrame);
            MONITORINFO targetMonitor{};
            targetMonitor.cbSize = sizeof(targetMonitor);
            GetMonitorInfoW(MonitorFromWindow(fixture.host,
                MONITOR_DEFAULTTONEAREST), &targetMonitor);
            const RECT work = targetMonitor.rcWork;
            targetPlacementValid = placedFrame.left >= work.left &&
                placedFrame.top >= work.top && placedFrame.right <= work.right &&
                placedFrame.bottom <= work.bottom &&
                placedFrame.right - placedFrame.left == preservedWidth &&
                placedFrame.bottom - placedFrame.top == preservedHeight;
            independentOwnerPreserved = GetWindow(editor, GW_OWNER) == nullptr;
            targetMainIsScoped =
                (GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;

            SetForegroundWindow(editor);

            QWidget popup(&window, Qt::Popup);
            popup.resize(160, 80);
            popup.show();
            const HWND popupWindow = reinterpret_cast<HWND>(popup.winId());
            SetForegroundWindow(popupWindow);
            Sleep(250);
            QCoreApplication::processEvents();
            popupKeptForeground = popup.isVisible();

            AllowSetForegroundWindow(process.dwProcessId);
            static const UINT requestMessage = RegisterWindowMessageW(
                L"VideoProcessor.ConfigTests.ZOrderFixture.RequestForeground.v1");
            PostMessageW(fixture.host, requestMessage, 0, 0);
            // A visible Config window is now intentionally system-topmost.
            // The host may or may not receive foreground under Windows focus
            // policy, but it must not demote Config from the topmost band.
            Sleep(250);
            Sleep(250);
            QCoreApplication::processEvents();
            externalForegroundKeepsConfigTopmost =
                (GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
            RECT hostAfter{};
            GetWindowRect(fixture.host, &hostAfter);
            hostUnchanged = EqualRect(&hostBefore, &hostAfter) &&
                GetWindowLongPtrW(fixture.host, GWL_STYLE) == styleBefore &&
                GetWindowLongPtrW(fixture.host, GWL_EXSTYLE) == exStyleBefore &&
                (exStyleBefore & WS_EX_TOPMOST) != 0 &&
                (styleBefore & WS_POPUP) != 0;
            popup.hide();
            SetForegroundWindow(editor);
            AllowSetForegroundWindow(process.dwProcessId);
            PostMessageW(fixture.host, requestMessage, 0, 0);
            const ULONGLONG foregroundDeadline = GetTickCount64() + 1500;
            while (GetTickCount64() < foregroundDeadline)
            {
                QCoreApplication::processEvents();
                Sleep(5);
            }
            // A topmost style bit alone is insufficient: a second topmost
            // fullscreen window can still cover Config after VP is activated.
            editorAboveReactivatedHost = appearsAbove(editor, fixture.host);

            SetWindowPos(editor, nullptr, work.right - 100, work.bottom - 100,
                0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            RECT manuallyMoved{};
            GetWindowRect(editor, &manuallyMoved);
            Sleep(250);
            QCoreApplication::processEvents();
            RECT afterLease{};
            GetWindowRect(editor, &afterLease);
            manualMovePreserved = EqualRect(&manuallyMoved, &afterLease) != FALSE;
            window.hide();
            window.reveal();
            QCoreApplication::processEvents();
            QCoreApplication::processEvents();
            GetWindowRect(editor, &placedFrame);
            repeatRevealClamped = placedFrame.left >= work.left &&
                placedFrame.top >= work.top && placedFrame.right <= work.right &&
                placedFrame.bottom <= work.bottom;
            window.hide();
        }
        PostThreadMessageW(process.dwThreadId, WM_QUIT, 0, 0);
        WaitForSingleObject(process.hProcess, 3000);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    DestroyWindow(receiver);

    require(launched, "Cannot launch external VP z-order fixture process");
    require(fixture.owner && fixture.host,
        "External VP z-order fixture did not publish its windows");
    require(spoofedTargetRejected,
        "Presentation target handoff accepted a spoofed process id");
    require(targetPlacementValid,
        "Reveal did not preserve size and fully clamp Config to target monitor work area");
    require(independentOwnerPreserved,
        "Presentation target handoff assigned Config a native owner");
    require(targetMainIsScoped,
        "Presentation-owned Config was not scoped above topmost fullscreen");
    require(manualMovePreserved,
        "Visible Config was pulled back after a manual move");
    require(repeatRevealClamped,
        "Re-hide/reveal did not return Config to the presentation target monitor");
    require(popupKeptForeground,
        "Natural Config ownership closed a same-process popup unexpectedly");
    require(externalForegroundKeepsConfigTopmost,
        "Visible Config lost topmost placement after external foreground activation");
    require(hostUnchanged,
        "Config foreground recovery changed fullscreen host rect or styles");
    require(editorAboveReactivatedHost,
        "Reactivating VP placed its topmost fullscreen host above Config");
}

void testSyntheticPresentationTargetClamp()
{
    const QRect workArea(-1920, 40, 1920, 1040);
    const QRect offscreenFrame(1700, 900, 1040, 700);
    const QRect placed = ConfigEditorPlacement::ClampFrameToWorkArea(
        offscreenFrame, workArea);
    require(placed.size() == offscreenFrame.size(),
        "Presentation placement changed the Config window size");
    require(workArea.contains(placed),
        "Presentation placement did not fully clamp to a synthetic monitor work area");
    if (GetSystemMetrics(SM_CMONITORS) < 2)
        std::cout << "INFO physical two-monitor placement skipped: only one monitor; "
            "synthetic negative-origin clamp plus live target HWND coverage ran" << std::endl;
}

void testVisiblePresentationTargetUpdateMovesEditor()
{
    if (QGuiApplication::platformName().compare(
        QStringLiteral("windows"), Qt::CaseInsensitive) != 0 ||
        GetSystemMetrics(SM_CMONITORS) < 2)
        return;

    std::vector<RECT> monitors;
    EnumDisplayMonitors(nullptr, nullptr, collectMonitorRects,
        reinterpret_cast<LPARAM>(&monitors));
    require(monitors.size() >= 2,
        "Two-monitor placement fixture could not enumerate two monitors");

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
        L"VP placement owner", WS_OVERLAPPEDWINDOW, 0, 0, 320, 200,
        nullptr, nullptr, instance, nullptr);
    HWND firstTarget = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
        L"VP first presentation target", WS_POPUP,
        monitors[0].left, monitors[0].top, 320, 200,
        nullptr, nullptr, instance, nullptr);
    HWND secondTarget = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
        L"VP second presentation target", WS_POPUP,
        monitors[1].left, monitors[1].top, 320, 200,
        nullptr, nullptr, instance, nullptr);
    require(owner && firstTarget && secondTarget,
        "Cannot create presentation-target placement fixtures");
    ShowWindow(firstTarget, SW_SHOWNOACTIVATE);
    ShowWindow(secondTarget, SW_SHOWNOACTIVATE);

    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory),
        reinterpret_cast<quintptr>(owner), true);
    const HWND editor = reinterpret_cast<HWND>(window.effectiveWinId());
    const UINT targetMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.PresentationTarget.v1");
    auto updateTarget = [editor, targetMessage](HWND target)
    {
        DWORD_PTR acknowledged = 0;
        require(SendMessageTimeoutW(editor, targetMessage, GetCurrentProcessId(),
            reinterpret_cast<LPARAM>(target), SMTO_ABORTIFHUNG | SMTO_BLOCK,
            1000, &acknowledged) && acknowledged == 1,
            "Presentation target update was not accepted");
        QCoreApplication::processEvents();
    };

    updateTarget(firstTarget);
    window.reveal();
    QCoreApplication::processEvents();
    require(MonitorFromWindow(editor, MONITOR_DEFAULTTONEAREST) ==
        MonitorFromWindow(firstTarget, MONITOR_DEFAULTTONEAREST),
        "Initial Config reveal did not use the current VP monitor");

    updateTarget(secondTarget);
    require(MonitorFromWindow(editor, MONITOR_DEFAULTTONEAREST) ==
        MonitorFromWindow(secondTarget, MONITOR_DEFAULTTONEAREST),
        "Visible Config did not move when VP's presentation monitor changed");

    window.hide();
    DestroyWindow(secondTarget);
    DestroyWindow(firstTarget);
    DestroyWindow(owner);
}

void testNormalWindowArchitectureHasNoLeasePolling()
{
    const QByteArray source = readBytes(repositoryPath(QStringLiteral(
        "src/VideoProcessor-Config/ConfigEditorWindow.cpp")));
    require(!source.contains("ownerMonitor_") &&
        !source.contains("maintainForegroundLease") &&
        !source.contains("maintainPopupZOrder") &&
        !source.contains("setInterval(200)"),
        "Config editor still contains polling, popup, or foreground lease logic");
}

void testShaderProfileIntentIsRetainedBeforeRendererConstruction()
{
    const QByteArray source = readBytes(repositoryPath(QStringLiteral(
        "src/VideoProcessor-GUI/VideoProcessorDlg.cpp")));
    const qsizetype functionStart = source.indexOf(
        "void CVideoProcessorDlg::ApplyUnifiedProfileSnapshot(");
    const qsizetype functionEnd = source.indexOf(
        "void CVideoProcessorDlg::QueueUnifiedQueueProfileReset(",
        functionStart);
    require(functionStart >= 0 && functionEnd > functionStart,
        "Cannot locate unified profile snapshot application");
    const QByteArray applyPath = source.mid(functionStart,
        functionEnd - functionStart);
    const qsizetype retain = applyPath.indexOf(
        "m_requestedShaderProfiles = std::move(shaderProfiles);");
    const qsizetype transitionGuard = applyPath.indexOf(
        "const bool selectedRendererDiffers");
    const qsizetype missingRendererGuard = applyPath.indexOf(
        "if (!m_videoRenderer)");
    const qsizetype apply = applyPath.indexOf(
        "m_videoRenderer->SelectShaderProfiles(");
    require(retain >= 0 && transitionGuard > retain &&
        missingRendererGuard > retain && apply > missingRendererGuard,
        "Shader profile intent is not retained before renderer-transition "
        "and missing-renderer exits");
}

void testSharedProfileListControllerContract()
{
    QWidget parent;
    QListWidget list;
    list.setDragDropMode(QAbstractItemView::InternalMove);
    QPushButton add;
    QPushButton remove;
    QPushButton up;
    QPushButton down;
    QStringList sections = { QStringLiteral("profile.root"),
        QStringLiteral("profile.second") };
    int dirtyCount = 0;
    int detailLoads = 0;

    ProfileListPolicy policy;
    policy.sections = [&sections] { return sections; };
    policy.displayName = [](const QString& section)
        { return section.section(u'.', -1); };
    policy.addProfile = [&sections]
    {
        const QString section = QStringLiteral("profile.third");
        sections.push_back(section);
        return section;
    };
    policy.removeProfile = [&sections](const QString& section)
    {
        return sections.removeOne(section);
    };
    policy.normalizeForOrdering = [](const QString& section)
        { return section; };
    policy.moveAfter = [&sections](const QString& wanted,
        const QString& previous)
    {
        if (wanted == previous) return false;
        const int previousIndex = sections.indexOf(previous);
        const int wantedIndex = sections.indexOf(wanted);
        if (previousIndex < 0 || wantedIndex < 0) return false;
        sections.removeAt(wantedIndex);
        sections.insert(sections.indexOf(previous) + 1, wanted);
        return true;
    };
    policy.markDirty = [&dirtyCount] { ++dirtyCount; };

    ProfileListController controller(&parent, &parent, &list, &add, &remove,
        &up, &down, std::move(policy));
    controller.setCurrentChanged([&detailLoads](QListWidgetItem*)
        { ++detailLoads; });
    controller.refresh(QStringLiteral("profile.root"));
    require(list.count() == 2 && list.currentRow() == 0,
        "Shared profile component did not load the requested edit selection");
    require(list.item(0)->text() == QStringLiteral("root  (Default)"),
        "Shared profile component did not derive Default from first position");
    require(remove.isEnabled() && !up.isEnabled() && down.isEnabled(),
        "Shared profile component exposed incorrect first-row actions");

    controller.updateCurrentLabel(QStringLiteral("Live name"));
    require(list.item(0)->text() == QStringLiteral("Live name  (Default)"),
        "Shared profile component did not update its current name immediately");
    down.click();
    require(sections == QStringList{ QStringLiteral("profile.second"),
        QStringLiteral("profile.root") } && list.currentRow() == 1,
        "Shared profile component did not persist button reordering");

    require(list.model()->moveRow(QModelIndex(), 1, QModelIndex(), 0),
        "Shared profile component rejected model drag reordering");
    require(sections.front() == QStringLiteral("profile.root") &&
        list.currentRow() == 0,
        "Shared profile component did not persist drag reordering");

    add.click();
    require(sections.back() == QStringLiteral("profile.third") &&
        list.currentItem()->data(Qt::UserRole).toString() ==
            QStringLiteral("profile.third"),
        "Shared profile component did not add and select a profile");
    answerMessageBox(QMessageBox::Yes);
    remove.click();
    require(!sections.contains(QStringLiteral("profile.third")) &&
        list.count() == 2,
        "Shared profile component did not remove its selected profile");
    require(dirtyCount >= 4 && detailLoads >= 5,
        "Shared profile component did not publish mutations and selection loads");
}

void testLimitedTransportGammaNoticeAndCorrection()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create transport fixture");
    file.write("[vprenderer.Default]\nsdr_target_nits: 100\nsdr_black_nits: 0\n"
        "[vprenderer.color.First]\noutput_gamma: 2.2\noutput_range: limited\noutput_transport_gamma: 2.4\ncalibration_lut_enabled: false\n"
        "[vprenderer.color.Second]\noutput_transport_gamma: 2.4\n");
    file.close();
    const auto original = readBytes(path);
    {
        ConfigEditorWindow window(path, 0, true);
        auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.color.profiles");
        auto* display = requireControl<QComboBox>(window, "config.vprenderer.color.output_gamma");
        auto* range = requireControl<QComboBox>(window, "config.vprenderer.color.output_range");
        auto* transport = requireControl<QComboBox>(window, "config.vprenderer.color.output_transport_gamma");
        auto* flag = requireControl<QCheckBox>(window, "config.vprenderer.color.diagnostic_allow_limited_g22");
        auto* notice = requireControl<QLabel>(window, "config.vprenderer.color.transport_gamma_notice");
        auto* match = requireControl<QPushButton>(window, "config.vprenderer.color.match_transport_gamma");
        require(notice->text().contains("gamma mismatch") && !match->isHidden(), "Missing explicit gamma mismatch and correction");
        profiles->setCurrentRow(1);
        require(notice->text().contains("display gamma 2.2") && match->isEnabled(), "Inherited display/range did not drive notice");
        require(readBytes(path) == original, "Inspecting profiles changed saved settings");
        match->click();
        require(transport->currentData() == "2.2" && flag->isChecked(), "Correction did not update transport and beta flag");
        require(notice->text().contains("not an exact pure-2.2") && match->isHidden(), "G22 incorrectly reported as exact agreement");
        selectData(display, "2.4");
        match->click();
        require(transport->currentData() == "2.4" && !flag->isChecked(), "G24 correction did not clear beta flag");
        selectData(display, "2.6");
        require(notice->text().contains("no matching declaration") && match->isHidden(), "Unsupported gamma offered an invented correction");
        requireControl<QRadioButton>(window, "config.vprenderer.color.calibration_method.lut")->click();
        require(notice->text().contains("cannot be inferred") && match->isHidden(), "LUT input gamma treated as its output gamma");
        requireControl<QRadioButton>(window, "config.vprenderer.color.calibration_method.vp")->click();
        selectData(range, "full");
        require(notice->isHidden() && match->isHidden(), "Full output has a Limited warning");
        selectData(display, "2.2");
        selectData(range, "limited");
        match->click();
        save(window);
    }
    const auto saved = readBytes(path).replace("\r\n", "\n");
    require(saved.contains("[vprenderer.color.first]\noutput_gamma: 2.2\noutput_range: limited\noutput_transport_gamma: 2.4") ||
        saved.contains("[vprenderer.color.First]\noutput_gamma: 2.2\noutput_range: limited\noutput_transport_gamma: 2.4"), "Correction changed a different profile");
    ConfigEditorWindow reloaded(path, 0, true);
    requireControl<QListWidget>(reloaded, "config.vprenderer.color.profiles")->setCurrentRow(1);
    require(requireControl<QComboBox>(reloaded, "config.vprenderer.color.output_gamma")->currentData() == "2.2" &&
        requireControl<QComboBox>(reloaded, "config.vprenderer.color.output_transport_gamma")->currentData() == "2.2" &&
        requireControl<QCheckBox>(reloaded, "config.vprenderer.color.diagnostic_allow_limited_g22")->isChecked(), "Correction failed to persist");
}

void testCalibratedUiDefaultsAndDerivedTransport()
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    {
        ConfigEditorWindow window(path, 0, true);
        window.selectPage(13);
        require(requireControl<QStackedWidget>(window, QStringLiteral("settingsPages"))->currentIndex() == 16,
            "Old Output page link did not open the combined page");
        auto combo = [&](const char* name) { return requireControl<QComboBox>(window, QString::fromLatin1(name)); };
        require(combo("config.vprenderer.color.output_gamma")->currentData() == QStringLiteral("2.2"), "Fresh display gamma is not 2.2");
        require(combo("config.vprenderer.color.sdr_input_transfer")->currentData() == QStringLiteral("2.4"), "Fresh input gamma is not 2.4");
        require(combo("config.vprenderer.scaling.display_bit_depth")->currentData() == QStringLiteral("output"), "Fresh dither depth does not follow output");
        require(requireControl<QLineEdit>(window, QStringLiteral("config.vprenderer.sdr_target_nits"))->text() == QStringLiteral("100"), "Fresh target nits is not 100");
        require(requireControl<QLineEdit>(window, QStringLiteral("config.vprenderer.sdr_black_nits"))->text() == QStringLiteral("0"), "Fresh target black is not 0");
        auto* range = combo("config.vprenderer.color.output_range");
        auto* gamma = combo("config.vprenderer.color.output_transport_gamma");
        auto* flag = requireControl<QCheckBox>(window, QStringLiteral("config.vprenderer.color.diagnostic_allow_limited_g22"));
        require(range->currentData() == QStringLiteral("full") && !gamma->isEnabled(), "Full does not disable Limited transport");
        require(combo("config.vprenderer.color.output_gamma")->findData(QString()) < 0, "Fresh root omission can recreate a duplicate default row");
        require(range->findData(QStringLiteral("AUTO")) < 0 && combo("config.vprenderer.color.output_gamma")->findData(QStringLiteral("AUTO")) < 0, "Fresh calibrated selector exposes Auto");
        selectData(range, QStringLiteral("limited"));
        require(gamma->isEnabled() && flag->isChecked() && !flag->isEnabled(), "Limited2.2 flag not derived");
        selectData(gamma, QStringLiteral("2.4"));
        require(!flag->isChecked(), "Limited2.4 did not clear flag");
        selectData(gamma, QStringLiteral("2.2"));
        selectData(range, QStringLiteral("full"));
        require(!flag->isChecked() && gamma->currentData() == QStringLiteral("2.2"), "Full did not preserve dormant transfer and clear flag");
        save(window);
    }
    const QByteArray saved = readBytes(path);
    require(saved.contains("sdr_target_nits: 100") && saved.contains("sdr_black_nits: 0") && saved.contains("output_gamma: 2.2") && saved.contains("diagnostic_allow_limited_g22: false"), "Fresh defaults did not persist");
    ConfigEditorWindow reloaded(path, 0, true);
    auto* range = requireControl<QComboBox>(reloaded, QStringLiteral("config.vprenderer.color.output_range"));
    selectData(range, QStringLiteral("limited"));
    save(reloaded);
    require(readBytes(path).contains("diagnostic_allow_limited_g22: true"), "Reloaded Limited selection did not persist its flag");
}

void testCalibratedLegacyAndInheritedOutputPreserved()
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("VideoProcessor.cfg"));
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create legacy fixture");
    file.write("[vprenderer.Default]\nsdr_target_nits: 175\nsdr_black_nits: auto\n[vprenderer.color.Default]\noutput_gamma: auto\nsdr_input_transfer: 2.4\noutput_range: limited\noutput_transport_gamma: 2.2\ndiagnostic_allow_limited_g22: false\n[vprenderer.color.Full]\noutput_range: full\n[vprenderer.color.Unrelated]\noutput_range: limited\noutput_transport_gamma: 2.2\ndiagnostic_allow_limited_g22: false\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* flag = requireControl<QCheckBox>(window, QStringLiteral("config.vprenderer.color.diagnostic_allow_limited_g22"));
    require(!flag->isChecked(), "Opening legacy mismatch silently enabled experiment");
    save(window);
    require(readBytes(path).contains("output_gamma: auto") && readBytes(path).contains("sdr_target_nits: 175"), "Legacy calibration changed");
    auto* gamma = requireControl<QComboBox>(window, QStringLiteral("config.vprenderer.color.output_transport_gamma"));
    selectData(gamma, QStringLiteral("2.4"));
    selectData(gamma, QStringLiteral("2.2"));
    require(flag->isChecked(), "Edited base did not enable Limited2.2");
    auto* profiles = requireControl<QListWidget>(window, QStringLiteral("config.vprenderer.color.profiles"));
    profiles->setCurrentRow(1);
    require(!flag->isChecked() && !gamma->isEnabled(), "Full child inherited incompatible flag");
    profiles->setCurrentRow(2);
    require(!flag->isChecked(), "Editing base repaired an unrelated legacy gate");
    requireControl<QPushButton>(window, QStringLiteral("config.vprenderer.color.add_profile"))->click();
    profiles->setCurrentRow(2);
    require(!flag->isChecked(), "Adding profile repaired an unrelated legacy gate");
    require(QMetaObject::invokeMethod(gamma, "activated", Qt::DirectConnection, Q_ARG(int, gamma->currentIndex())), "Cannot activate existing transport choice");
    require(flag->isChecked(), "Reselecting legacy2.2 did not synchronize gate");
    save(window);
    ConfigEditorWindow reloaded(path, 0, true);
    auto* reloadedProfiles = requireControl<QListWidget>(reloaded, QStringLiteral("config.vprenderer.color.profiles"));
    reloadedProfiles->setCurrentRow(1);
    require(!requireControl<QCheckBox>(reloaded, QStringLiteral("config.vprenderer.color.diagnostic_allow_limited_g22"))->isChecked(), "Child flag changed on reload");
}

void testUnifiedColorOutputMigrationAndTransferRoundTrip()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot create migration fixture");
    const QByteArray original = R"cfg([vprenderer.Default]
quality: high
[vprenderer.color.Rec709]
shortcut: F5
output_gamma: 2.2
sdr_input_transfer: bt1886
[vprenderer.color.BT2020]
shortcut: F6
sdr_target_primaries: bt2020
[vprenderer.output.First]
# retain output comment
output_range: limited
output_transport_gamma: 2.2
diagnostic_allow_limited_g22: true
diagnostic_allow_full_g22: true
shortcut: F9
[vprenderer.output.Unused]
# preserve inactive custom setting
unknown_future_key: retained
output_range: full
)cfg";
    file.write(original); file.close();
    ConfigEditorWindow window(path, 0, true);
    require(window.findChild<QListWidget*>("config.vprenderer.output.profiles") == nullptr,
        "An independent Output profile list remains");
    auto* profiles = requireControl<QListWidget>(window, "config.vprenderer.color.profiles");
    require(profiles->count() == 2, "Migration changed Color profile count");
    auto* range = requireControl<QComboBox>(window, "config.vprenderer.color.output_range");
    require(range->currentData().toString() == "limited", "First Output was not copied to first Color");
    profiles->setCurrentRow(1);
    require(range->currentData().toString() == "limited", "First Output was not copied to second Color");
    require(requireControl<QLineEdit>(window,"config.vprenderer.color.shortcut")->text() == "F6",
        "Output shortcut replaced Color shortcut");
    selectData(requireControl<QComboBox>(window,"config.vprenderer.color.hdr_tone_map_target_gamma"), "2.6");
    requireControl<QCheckBox>(window,"config.vprenderer.color.sdr_adjust_gamma")->setCheckState(Qt::Unchecked);
    save(window);
    const QByteArray saved = readBytes(path);
    require(saved.contains("[legacy_output.first]") && saved.contains("[legacy_output.unused]") &&
        saved.contains("# retain output comment") && saved.contains("unknown_future_key: retained") &&
        saved.contains("diagnostic_allow_full_g22: true"), "Migration discarded old settings/comments");
    const auto backups = QDir(directory.path()).entryList({"*.before-unified-color-output.*.bak"},QDir::Files);
    require(backups.size() == 1 && readBytes(directory.filePath(backups.front())) == original,
        "Migration did not preserve an exact original-file backup");
    ConfigEditorWindow reloaded(path, 0, true);
    requireControl<QListWidget>(reloaded,"config.vprenderer.color.profiles")->setCurrentRow(1);
    require(requireControl<QComboBox>(reloaded,"config.vprenderer.color.hdr_tone_map_target_gamma")->currentData().toString() == "2.6",
        "LUT domain changed on reload");
    require(requireControl<QCheckBox>(reloaded,"config.vprenderer.color.sdr_adjust_gamma")->checkState() == Qt::Unchecked,
        "Explicit pass-through changed on reload");
    require(!hasPendingConfigurationChanges(reloaded),
        "Reload unexpectedly scheduled another migration");
    ConfigEditorCore::ConfigDocument unchanged;
    ConfigEditorCore::SaveResult result;
    std::wstring error;
    require(unchanged.Load(path.toStdWString(), error), "Cannot reload migrated document");
    require(ConfigEditorCore::SaveSafely(unchanged, result, error), "Cannot save migrated document");
    require(result.backupPath.empty(), "Second save unnecessarily repeated migration backup");
    require(readBytes(path) == saved, "Migration/save is not idempotent");
}

void testTargetDropdownRefreshesInline()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    QList<ConfigEditorWindow::Target> discovered = {
        { QStringLiteral("remote-a"), QStringLiteral("STUDY (192.168.1.20)"),
            QStringLiteral("192.168.1.20"), 41686 },
        { QStringLiteral("remote-b"), QStringLiteral("DEN (192.168.1.21)"),
            QStringLiteral("192.168.1.21"), 41686 }
    };
    int scans = 0;
    window.setTargetRefresh([&] { ++scans; });
    window.setDiscoveredTargets(discovered);
    auto* choice = requireControl<QComboBox>(window, "config.targetChoice");
    auto* refresh = requireControl<QToolButton>(window, "config.refreshTargets");
    auto* caption = requireControl<QLabel>(window, "configTargetCaption");
    require(choice->currentText() == QStringLiteral("This computer") &&
        choice->count() == 4 &&
        choice->itemText(1).startsWith(QStringLiteral("STUDY")) &&
        choice->itemText(2).startsWith(QStringLiteral("DEN")),
        "Discovered targets were not offered in the header dropdown");
    require(caption->text() == QStringLiteral("Configure VP:") &&
        choice->property("targetSelector").toBool() &&
        refresh->property("targetRefresh").toBool() &&
        !refresh->icon().isNull(),
        "The compact target label or styled refresh control is missing");
    choice->ensurePolished();
    caption->ensurePolished();
    require(choice->height() == 24 && refresh->height() == 24 &&
        refresh->iconSize() == QSize(14, 14) &&
        choice->font().pixelSize() == caption->font().pixelSize(),
        "Target selector and refresh control are larger than the caption");
    require(refresh->toolTip().contains(QStringLiteral("Refresh")) &&
        scans == 0, "Target refresh ran before the user requested it");
    window.show();
    QApplication::processEvents();
    choice->showPopup();
    QApplication::processEvents();
    auto* popup = choice->view();
    const int finalRowBottom = popup->visualRect(
        popup->model()->index(choice->count() - 1, 0)).bottom();
    require(popup->viewport()->height() > finalRowBottom &&
        !popup->horizontalScrollBar()->isVisible(),
        "The target popup clipped its final choice");
    const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!captures.isEmpty())
        popup->window()->grab().save(QDir(captures).filePath(
            QStringLiteral("target-popup-after-fix.png")));
    choice->hidePopup();
    choice->clearFocus();
    QApplication::processEvents();
    const QImage selector = choice->grab().toImage();
    require(selector.pixel(0, selector.height() / 2) ==
            selector.pixel(selector.width() - 1, selector.height() / 2),
        "The target selector's right border is missing");
    if (!captures.isEmpty())
        selector.save(QDir(captures).filePath(
            QStringLiteral("target-selector-corners.png")));
    const QColor leftCorner(selector.pixel(1, 1));
    const QColor rightCorner(selector.pixel(selector.width() - 2, 1));
    require(rightCorner.red() > 25 &&
            std::abs(leftCorner.red() - rightCorner.red()) < 20 &&
            std::abs(leftCorner.green() - rightCorner.green()) < 20,
        "The arrow fill clipped the target selector's rounded corner");
    window.hide();
    discovered.removeLast();
    refresh->click();
    window.setDiscoveredTargets(discovered);
    require(scans == 1 && choice->count() == 3 &&
        choice->currentText() == QStringLiteral("This computer") &&
        QApplication::activeModalWidget() == nullptr,
        "Refreshing targets did not update the dropdown in place");
    window.setDiscoveredTargets({
        { QStringLiteral("local-installation"), QStringLiteral("This computer (127.0.0.1)"),
            QStringLiteral("127.0.0.1"), 1 }, discovered.front() });
    require(choice->count() == 3,
        "The current VP appeared twice after LAN discovery");
    window.setDiscoveredTargets({
        { QStringLiteral("local-installation"), QStringLiteral("This computer (192.168.1.25)"),
			QStringLiteral("192.168.1.25"), 1, {}, true }, discovered.front() });
    require(choice->count() == 3 &&
        choice->currentText() == QStringLiteral("This computer"),
        "A restarted VP was treated as a second target after its address changed");
}

void exerciseRemoteTargetSwitch(bool automatic)
{
    using namespace ConfigurationRpcProtocol;
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    const std::string remoteBytes = readBytes(path).toStdString();
    WSADATA data{};
    require(WSAStartup(MAKEWORD(2, 2), &data) == 0,
        "Cannot initialize the RPC stall fixture");
    struct WinsockCleanup { ~WinsockCleanup() { WSACleanup(); } } cleanup;
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    require(listener != INVALID_SOCKET, "Cannot open the RPC stall listener");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    require(bind(listener, reinterpret_cast<sockaddr*>(&address),
        sizeof(address)) == 0 && listen(listener, 1) == 0,
        "Cannot listen for the stalled RPC request");
    int addressSize = sizeof(address);
    require(getsockname(listener, reinterpret_cast<sockaddr*>(&address),
        &addressSize) == 0, "Cannot read the RPC stall port");
    ConfigEditorWindow window(path, 0, true, {}, {},
        {}, 41686, {}, true, !automatic);
    window.show();
    QApplication::processEvents();

    // Start the listener deadline after Config has finished constructing.
    std::thread stalledServer([listener, path = path.toStdString(), remoteBytes]
    {
        const auto receiveExact = [](SOCKET socket, uint8_t* bytes, size_t count)
        {
            while (count != 0)
            {
                const int received = recv(socket,
                    reinterpret_cast<char*>(bytes), static_cast<int>(count), 0);
                if (received <= 0) return false;
                bytes += received;
                count -= received;
            }
            return true;
        };
        for (int request = 0; request < 3; ++request)
        {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(listener, &readable);
            timeval timeout{ 2, 0 };
            if (select(0, &readable, nullptr, nullptr, &timeout) <= 0) break;
            const SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) break;
            std::array<uint8_t, HeaderBytes> header{};
            uint8_t compatibility[2]{};
            if (!receiveExact(client, header.data(), header.size()) ||
                !receiveExact(client, compatibility, sizeof(compatibility)))
            {
                closesocket(client);
                break;
            }
            const uint16_t operation = Read16(header.data() + 6);
            Frame response;
            response.operation = operation | ResponseFlag;
            if (operation == static_cast<uint16_t>(Operation::GetCapabilities))
            {
                Write16(response.payload, ConfigurationCompatibilityVersion);
                WriteString(response.payload, "1.3.test");
                for (int list = 0; list < 6; ++list)
                    Write32(response.payload, 0);
            }
            else if (operation == static_cast<uint16_t>(Operation::GetConfig))
            {
                WriteString(response.payload, path);
                WriteString(response.payload, remoteBytes);
            }
            std::vector<uint8_t> wire;
            Encode(response, wire);
            if (request == 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(450));
            size_t sent = 0;
            while (sent < wire.size())
            {
                const int count = send(client,
                    reinterpret_cast<const char*>(wire.data() + sent),
                    static_cast<int>(wire.size() - sent), 0);
                if (count <= 0) break;
                sent += count;
            }
            closesocket(client);
        }
        closesocket(listener);
    });
    struct ThreadJoin
    {
        std::thread& thread;
        ~ThreadJoin() { if (thread.joinable()) thread.join(); }
    } join{ stalledServer };

    QElapsedTimer dispatch;
    dispatch.start();
    window.setDiscoveredTargets({
        { QStringLiteral("stalled"), QStringLiteral("SLOW VP"),
            QStringLiteral("localhost"), ntohs(address.sin_port) }
    });
    auto* choice = requireControl<QComboBox>(window, "config.targetChoice");
    require(choice->count() == (automatic ? 3 : 4) &&
        choice->itemText(automatic ? 1 : 2) ==
        QStringLiteral("SLOW VP"), "Stalled VP was not offered in the selector");
    if (!automatic)
    {
        dispatch.restart();
        QMetaObject::invokeMethod(choice, "activated", Qt::DirectConnection,
            Q_ARG(int, 2));
    }
    require(dispatch.elapsed() < 250,
        "Connecting to a remote VP blocked the UI thread");
    auto* overlay = requireControl<QWidget>(window,
        "config.targetSwitchOverlay");
    auto* title = requireControl<QLabel>(window,
        "config.targetSwitchTitle");
    require(overlay->isVisible() && title->text().contains("SLOW VP"),
        "Remote switching did not show its loading screen");
    bool heartbeat = false;
    QEventLoop eventLoop;
    QTimer::singleShot(30, &window, [&] { heartbeat = true; });
    QTimer::singleShot(100, &eventLoop, &QEventLoop::quit);
    eventLoop.exec();
    require(heartbeat && overlay->isVisible(),
        "The loading screen did not stay responsive during the stalled request");
    const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!automatic && !captures.isEmpty())
        window.grab().save(QDir(captures).filePath(
            QStringLiteral("target-switch-loading.png")));
    window.resize(1140, 760);
    QApplication::processEvents();
    require(overlay->geometry() == window.centralWidget()->rect(),
        "The loading screen did not follow a window resize");
    QElapsedTimer completion;
    completion.start();
    while (window.findChild<QWidget*>("config.targetSwitchOverlay") &&
        completion.elapsed() < 3000)
    {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    const auto* selectedTarget = requireControl<QComboBox>(window, "config.targetChoice");
    const auto* ok = requireControl<QPushButton>(window, "okConfiguration");
    const auto* status = requireControl<QLabel>(window, "configurationStatus");
    require(!window.findChild<QWidget*>("config.targetSwitchOverlay") &&
        selectedTarget->currentText() == QStringLiteral("SLOW VP") &&
        ok->isEnabled() && !window.awaitingTarget(),
        QStringLiteral("Remote switch after %1 ms: target=%2, OK=%3, awaiting=%4, status=%5")
            .arg(completion.elapsed()).arg(selectedTarget->currentText())
            .arg(ok->isEnabled()).arg(window.awaitingTarget()).arg(status->text())
            .toStdString().c_str());
}

void testRemoteTargetSwitchKeepsWindowResponsive()
{
    exerciseRemoteTargetSwitch(false);
}

void testRemoteOnlyAutomaticallyOpensSoleVp()
{
    exerciseRemoteTargetSwitch(true);
}

void testNoTargetStartupIsQuiet()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true, {}, {},
        {}, 41686, {}, true);
    auto* choice = requireControl<QComboBox>(window, "config.targetChoice");
    auto* title = requireControl<QLabel>(window, "config.targetSearchTitle");
    auto* progress = requireControl<QProgressBar>(window, "configTargetSearchProgress");
    require(choice->currentText() == QStringLiteral("Searching\u2026") &&
        title->text() == QStringLiteral("Looking for VideoProcessor\u2026") &&
        progress->minimum() == 0 && progress->maximum() == 0 &&
        !progress->isHidden() &&
        !requireControl<QPushButton>(window, "applyConfiguration")->isEnabled() &&
        !requireControl<QPushButton>(window, "okConfiguration")->isEnabled() &&
        QApplication::activeModalWidget() == nullptr,
        "No-target startup opened a prompt or allowed configuration writes");
    const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!captures.isEmpty())
    {
        window.show();
        QApplication::processEvents();
        window.grab().save(QDir(captures).filePath(
            QStringLiteral("target-search-loading.png")));
        window.hide();
    }
    window.setDiscoveredTargets({});
    require(choice->currentText() == QStringLiteral("Searching\u2026"),
        "An empty first scan hid the loading state");
    window.finishInitialTargetSearch();
    require(choice->currentText() == QStringLiteral("No target"),
        "The completed search did not show a quiet no-target state");
    require(title->text() == QStringLiteral("No VideoProcessor found") &&
        progress->isHidden(),
        "The search progress stayed visible after the initial search");
    window.setDiscoveredTargets({
        { QStringLiteral("remote-a"), QStringLiteral("STUDY"),
            QStringLiteral("192.168.1.20"), 41686 },
        { QStringLiteral("remote-b"), QStringLiteral("DEN"),
            QStringLiteral("192.168.1.21"), 41686 }
    });
    require(title->text() == QStringLiteral("Choose a VideoProcessor") &&
        choice->currentText() == QStringLiteral("Choose target"),
        "An available VP was still reported as not found after discovery");
}

void testOfflineFileStillOffersTargets()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true);
    auto* choice = requireControl<QComboBox>(window, "config.targetChoice");
    auto* refresh = requireControl<QToolButton>(window, "config.refreshTargets");
    require(choice->currentText() == QStringLiteral("This computer") &&
        requireControl<QPushButton>(window, "okConfiguration")->isEnabled(),
        "The local file was not editable without a running VP");
    int scans = 0;
    window.setTargetRefresh([&] { ++scans; });
    window.setDiscoveredTargets({
        { QStringLiteral("local-installation"), QStringLiteral("This computer (127.0.0.1)"),
			QStringLiteral("127.0.0.1"), 41686, {}, true }
    });
    require(choice->count() == 2 && choice->currentText() == QStringLiteral("This computer"),
        "Discovery duplicated the local file target");
    window.show();
    QApplication::processEvents();
    choice->showPopup();
    QApplication::processEvents();
    auto* popup = choice->view();
    require(popup->viewport()->height() > popup->visualRect(
            popup->model()->index(choice->count() - 1, 0)).bottom(),
        "The two-choice target popup clipped Enter address");
    choice->hidePopup();
    window.hide();
    auto* apply = requireControl<QPushButton>(window, "applyConfiguration");
    if (apply->isEnabled()) apply->click(); // Commit fixture migrations.
    auto* fullscreen = requireControl<QCheckBox>(window,
        QStringLiteral("config.general.fullscreen"));
    const bool changed = !fullscreen->isChecked();
    fullscreen->setChecked(changed);
    require(apply->isEnabled(), "Local edit did not enable Apply");
    apply->click();
    require(!hasPendingConfigurationChanges(window), "Local Apply did not save while VP was absent");
    ConfigEditorCore::ConfigDocument saved;
    std::wstring error;
    require(saved.Load(path.toStdWString(), error) &&
        saved.Get("general", "fullscreen") == (changed ? "true" : "false"),
        "Offline local Apply did not persist the edited configuration");
    window.setDiscoveredTargets({
        { QStringLiteral("remote-a"), QStringLiteral("STUDY (192.168.1.20)"),
            QStringLiteral("192.168.1.20"), 41686 }
    });
    require(choice->count() == 3 &&
        choice->itemText(1).startsWith(QStringLiteral("STUDY")),
        "Local file mode did not offer a discovered remote VP");
    refresh->click();
    require(scans == 1 && QApplication::activeModalWidget() == nullptr,
		"Local file mode did not refresh targets inline");
}

void testUnavailableRpcCanReturnToLocalFile()
{
    QTemporaryDir directory;
    const QString path = copyFixture(directory);
    ConfigEditorWindow window(path, 0, true, {}, {},
        QStringLiteral("127.0.0.1"), 1, QStringLiteral("This computer"));
    auto* choice = requireControl<QComboBox>(window, "config.targetChoice");
    require(choice->itemText(1) == QStringLiteral("This computer"),
        "Unavailable RPC target did not offer the local file");
    QElapsedTimer dispatch;
    dispatch.start();
    QMetaObject::invokeMethod(choice, "activated", Qt::DirectConnection,
        Q_ARG(int, 1));
    require(dispatch.elapsed() < 250 &&
        window.findChild<QWidget*>("config.targetSwitchOverlay"),
        "Local target loading blocked the UI or skipped its loading screen");
    QElapsedTimer completion;
    completion.start();
    while (window.findChild<QWidget*>("config.targetSwitchOverlay") &&
        completion.elapsed() < 5000)
    {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    require(requireControl<QComboBox>(window, "config.targetChoice")->currentText() ==
            QStringLiteral("This computer") &&
        requireControl<QPushButton>(window, "okConfiguration")->isEnabled(),
        "Selecting This computer did not recover the editable file after RPC failure");
}

void testRememberedTargetDoesNotFallBackToLocal()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true, {}, {},
        {}, 41686, {}, true, true,
        QStringLiteral("old-computer-no-longer-on-lan"),
        QStringLiteral("STUDY"));
    auto* choice = requireControl<QComboBox>(window, "config.targetChoice");
    require(choice->currentText() == QStringLiteral("STUDY (searching…)") &&
        choice->itemText(1) == QStringLiteral("This computer"),
        "The remembered remote did not remain selected while searching");
    window.setDiscoveredTargets({
        { QStringLiteral("local-installation"), QStringLiteral("This computer"),
            QStringLiteral("127.0.0.1"), 1, {}, true }
    });
    require(choice->currentText() == QStringLiteral("STUDY (searching…)") &&
        !requireControl<QPushButton>(window, "okConfiguration")->isEnabled(),
        "The remembered remote silently fell back to the local file");
    window.finishInitialTargetSearch();
    require(requireControl<QLabel>(window, "config.targetSearchTitle")->text()
            .contains(QStringLiteral("STUDY is unavailable")) &&
        choice->currentText() == QStringLiteral("STUDY (unavailable)"),
        "An unavailable remembered target was not explained");
    const QString captures = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!captures.isEmpty())
    {
        window.show();
        QApplication::processEvents();
        window.grab().save(QDir(captures).filePath(
            QStringLiteral("remembered-target-unavailable.png")));
        window.hide();
    }
    QMetaObject::invokeMethod(choice, "activated", Qt::DirectConnection,
        Q_ARG(int, 1));
    QElapsedTimer completion;
    completion.start();
    while (window.findChild<QWidget*>("config.targetSwitchOverlay") &&
        completion.elapsed() < 5000)
    {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    require(requireControl<QComboBox>(window, "config.targetChoice")->currentText() ==
            QStringLiteral("This computer") &&
        requireControl<QPushButton>(window, "okConfiguration")->isEnabled(),
        "The user could not explicitly choose local editing");
}

void testRemoteOnlyClientHasNoLocalFileTarget()
{
    QTemporaryDir directory;
    ConfigEditorWindow window(copyFixture(directory), 0, true, {}, {},
        {}, 41686, {}, true, false);
    auto* choice = requireControl<QComboBox>(window, "config.targetChoice");
    require(choice->count() == 2 &&
        choice->itemText(1) == QStringLiteral("Enter address…") &&
        !requireControl<QPushButton>(window, "okConfiguration")->isEnabled(),
        "A remote-only Config copy offered a local file target");
    window.setDiscoveredTargets({
        { QStringLiteral("lan-target"), QStringLiteral("LIVING ROOM"),
            QStringLiteral("localhost"), 1, {}, false }
    });
    require(window.findChild<QWidget*>("config.targetSwitchOverlay") &&
        choice->itemText(1) == QStringLiteral("LIVING ROOM") &&
        !requireControl<QPushButton>(window, "okConfiguration")->isEnabled(),
        "A remote-only first launch did not connect to its sole VP");
    QElapsedTimer completion;
    completion.start();
    while (window.findChild<QWidget*>("config.targetSwitchOverlay") &&
        completion.elapsed() < 10000)
    {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    window.finishInitialTargetSearch();
    require(!window.findChild<QWidget*>("config.targetSwitchOverlay") &&
        window.awaitingTarget() &&
        requireControl<QLabel>(window, "config.targetSearchTitle")->text() ==
            QStringLiteral("Choose a VideoProcessor") &&
        requireControl<QComboBox>(window, "config.targetChoice")->itemText(1) ==
            QStringLiteral("LIVING ROOM"),
        "A failed connection incorrectly said no VP was discovered");
    window.setDiscoveredTargets({
        { QStringLiteral("lan-target"), QStringLiteral("LIVING ROOM"),
            QStringLiteral("localhost"), 1, {}, false },
        { QStringLiteral("other-target"), QStringLiteral("STUDY"),
            QStringLiteral("other-host"), 41686, {}, false }
    });
    require(!window.findChild<QWidget*>("config.targetSwitchOverlay") &&
        requireControl<QComboBox>(window, "config.targetChoice")->count() == 4,
        "Multiple remote targets were selected without user choice");
}


void testSubtitleProfileTabRoundTrip()
{
    QTemporaryDir dir;
    const QString path=dir.filePath("VideoProcessor.cfg");
    QFile file(path); require(file.open(QIODevice::WriteOnly),"Cannot write subtitle profile fixture");
    file.write("[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
        "[vprenderer.zoom.First]\nsubtitle_fit: true\nautomatic_crop: true\n"
        "[vprenderer.subtitles.Classic]\ntype: classic\noffset_pixels: 0\ncycle_shortcut: Ctrl+Shift+T\n"
        "[vprenderer.subtitles.Gray]\ntype: generated_gray\noffset_pixels: 15\ncycle_shortcut: Ctrl+Shift+T\n");file.close();
    ConfigEditorWindow window(path,0,true);
    window.show(); QApplication::processEvents();
    auto* pages=requireControl<QStackedWidget>(window,"settingsPages");pages->setCurrentIndex(19);
    auto* list=requireControl<QListWidget>(window,"config.vprenderer.subtitles.profiles");
    require(list->count()==2,"Subtitle profiles missing");list->setCurrentRow(1);
    auto* type=requireControl<QComboBox>(window,"config.vprenderer.subtitles.type");
    auto* offset=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.offset_pixels");
    require(type->count()==4 && type->currentData().toString()=="generated_gray","Four subtitle styles not resolved");
    require(offset->text()=="15","Profile offset missing");
    require(type->itemText(1)=="Classic" && type->itemText(2)=="Move / Reconstruction (Beta)" && type->itemText(3)=="Move / Solid Background (Beta)","Subtitle labels do not match their stored types");
    auto* textColor=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_text_color");
    require(textColor->text()=="FFFFFF","Text color must default to original white");
    textColor->setText("B0B0B0");
    requireControl<QPushButton>(window,"config.vprenderer.subtitles.subtitle_text_color.picker.toggle");
    auto* color=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_generated_gray_color");
    auto* blur=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_generated_gray_blur_px");
    require(blur->isVisible(),"Reconstruction controls hidden");
    auto* choose=requireControl<QPushButton>(window,"config.vprenderer.subtitles.subtitle_generated_gray_color.picker.toggle");
    choose->click();QApplication::processEvents();
    auto* picker=dynamic_cast<InlineColorEditor*>(requireControl<QWidget>(window,"config.vprenderer.subtitles.subtitle_generated_gray_color.picker.editor"));
    require(picker!=nullptr,"Compact editor missing");
    require(!picker->isWindow() && picker->isVisible(),"Color picker must be embedded and non-modal");
    require(picker->findChildren<QLineEdit*>().isEmpty() && picker->findChildren<QPushButton*>().size()==48,
        "Compact picker must contain only basic swatches and color surfaces, without custom/numeric controls");
    requireControl<QWidget>(*picker,"hueSaturation");requireControl<QWidget>(*picker,"brightness");
    for(auto* swatch:picker->findChildren<QPushButton*>()) {
        require(swatch->size()==QSize(21,19),"Global button style enlarged a compact color swatch");
        require(picker->rect().contains(QRect(swatch->mapTo(picker,QPoint(0,0)),swatch->size())),"Basic color grid is clipped inside the compact picker");
    }
    auto* firstSwatch=requireControl<QPushButton>(*picker,"basicColor.0");
    auto* lastInFirstRow=requireControl<QPushButton>(*picker,"basicColor.7");
    auto* firstInSecondRow=requireControl<QPushButton>(*picker,"basicColor.8");
    require(firstSwatch->y()==lastInFirstRow->y() && firstInSecondRow->y()>firstSwatch->y(),"Basic colors must have eight columns and six rows");

    color->setText("18A7C3");
    require(picker->currentColor()==QColor("#18A7C3"),"Hex edits must synchronize the full-range picker");
    color->setText("18");require(color->text()=="18","Picker overwrote an incomplete hex edit");
    picker->setCurrentColor(QColor("#203040"));
    require(!QApplication::activeModalWidget(),"Inline editing opened a modal window");
    if(!qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES").isEmpty()) {
        window.resize(1180,1250);QApplication::processEvents();
        for(auto* parent=picker->parentWidget();parent;parent=parent->parentWidget())
            if(auto* scroll=qobject_cast<QScrollArea*>(parent)) {
                scroll->ensureWidgetVisible(picker);QApplication::processEvents();break;
            }
        window.grab().save(qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES")+"/subtitle-color-picker.png");
    }
    choose->click();QApplication::processEvents();
    require(!picker->isVisible(),"Inline color picker did not collapse");
    require(color->text()=="203040","Inline color selection failed");
    auto* headroom=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.minimum_headroom_pixels");
    require(headroom->text()=="12","Moved subtitle headroom default missing");headroom->setText("24");
    blur->setText("30");
    requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_generated_gray_border_width")->setText("2");
    list->setCurrentRow(0);
    auto* hold=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_hold_seconds");
    require(hold->isVisible() && !blur->isVisible(),"Classic/reconstruction visibility incorrect");
    require(requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_engage_drift_ms")->text()=="500","Classic engage default missing");
    require(requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_release_drift_ms")->text()=="2000","Classic release default missing");
    hold->setText("1.5");
    requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_engage_drift_ms")->setText("500");
    list->setCurrentRow(1);
    require(picker->currentColor()==QColor("#203040"),"Profile reload did not synchronize picker");
    auto* borderChoose=requireControl<QPushButton>(window,"config.vprenderer.subtitles.subtitle_generated_gray_border_color.picker.toggle");
    borderChoose->click();
    auto* borderPicker=dynamic_cast<InlineColorEditor*>(requireControl<QWidget>(window,"config.vprenderer.subtitles.subtitle_generated_gray_border_color.picker.editor"));
    require(borderPicker!=nullptr,"Compact border editor missing");
    borderPicker->setCurrentColor(QColor("#6C2E91"));borderChoose->click();
    require(color->text()=="203040","Border color changed background color");

    require(!window.findChild<QCheckBox*>("config.vprenderer.zoom.subtitle_fit"),"Legacy subtitle control remains on Zoom");
    window.setActiveProfileStatusForTesting({}, {}, {}, {}, {}, false, {}, {}, {}, "vprenderer.subtitles.gray");
    type->setCurrentIndex(type->findData("black"));offset->setText("22");
    require(color->isVisible() && !blur->isVisible(),"Solid mode must show shared appearance without reconstruction controls");
    require(color->text()=="203040","Switching styles discarded background color");
    auto checkVisibleRows=[&] {
        QApplication::processEvents();
        for(auto* field:window.findChildren<QLineEdit*>())
            if(field->objectName().startsWith("config.vprenderer.subtitles.") && field->isVisible())
            {
                require(field->parentWidget()->rect().contains(field->geometry()),"Subtitle control clipped by its row after style switch");
                for(auto* parent=field->parentWidget();parent;parent=parent->parentWidget())
                    if(parent->property("card").toBool()) {
                        require(parent->rect().contains(QRect(field->mapTo(parent,QPoint(0,0)),field->size())),"Subtitle control clipped by profile card after style switch");
                        break;
                    }
            }
    };
    checkVisibleRows();
    type->setCurrentIndex(2);checkVisibleRows();
    type->setCurrentIndex(3);checkVisibleRows();


    if(!qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES").isEmpty()) {
        window.resize(1180,1250); QApplication::processEvents();
        window.grab().save(qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES")+"/subtitle-solid.png");
        type->setCurrentIndex(2); QApplication::processEvents();
        auto* brightness=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_generated_gray_max_luminance");
        for(auto* parent=brightness->parentWidget();parent;parent=parent->parentWidget())
            if(auto* scroll=qobject_cast<QScrollArea*>(parent)) {
                scroll->ensureWidgetVisible(brightness); QApplication::processEvents();
                require(scroll->viewport()->rect().contains(QRect(brightness->mapTo(scroll->viewport(),QPoint(0,0)),brightness->size())),"Reconstruction controls cannot be reached by scrolling");
                break;
            }
        window.grab().save(qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES")+"/subtitle-reconstructed.png");
        list->setCurrentRow(0); QApplication::processEvents();
        window.grab().save(qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES")+"/subtitle-classic.png");
        list->setCurrentRow(1); type->setCurrentIndex(3);
    }
    save(window);
    ConfigEditorWindow reopened(path,0,true);
    requireControl<QListWidget>(reopened,"config.vprenderer.subtitles.profiles")->setCurrentRow(1);
    require(requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.type")->currentData().toString()=="black","Subtitle style not saved");
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.offset_pixels")->text()=="22","Subtitle offset not saved");
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.subtitle_text_color")->text()=="B0B0B0","Text color not saved");
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.subtitle_generated_gray_color")->text()=="203040","Solid color not saved");
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.subtitle_generated_gray_border_color")->text()=="6C2E91","Arbitrary border color not saved");
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.minimum_headroom_pixels")->text()=="24","Headroom not saved");
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.subtitle_generated_gray_border_width")->text()=="2","Border not saved");
    requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.type")->setCurrentIndex(2);
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.subtitle_generated_gray_blur_px")->text()=="30","Switching modes lost blur setting");
    requireControl<QListWidget>(reopened,"config.vprenderer.subtitles.profiles")->setCurrentRow(0);
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.subtitle_hold_seconds")->text()=="1.5","Classic hold not saved");

}

void testOffZoomHoldRoundTrip()
{
    QTemporaryDir dir;const QString path=dir.filePath("VideoProcessor.cfg");
    QFile file(path);require(file.open(QIODevice::WriteOnly),"Cannot write Off hold fixture");
    file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
        "[vprenderer.subtitles.Visibility]\ntype: off\n# keep user comment\n");file.close();
    { ConfigEditorWindow migrating(path,0,true);save(migrating); }
    ConfigEditorWindow window(path,0,true);window.show();QApplication::processEvents();
    requireControl<QStackedWidget>(window,"settingsPages")->setCurrentIndex(19);QApplication::processEvents();
    auto* type=requireControl<QComboBox>(window,"config.vprenderer.subtitles.type");
    auto* hold=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.off_zoom_hold_seconds");
    require(type->currentData().toString()=="off" && hold->isVisible(),"Off zoom hold must be visible in Off");
    auto* hint=requireControl<QComboBox>(window,"config.vprenderer.subtitles.subtitle_script_hint");
    auto* cadence=requireControl<QComboBox>(window,"config.vprenderer.subtitles.subtitle_analysis_cadence");
    require(!cadence->isVisible() && cadence->currentData().toString()=="paired","Off must hide the default paired analysis mode");
    require(!hint->isVisible(),"Off must not offer a glyph script hint");
    require(hold->text()=="2","Off zoom hold must default to two seconds");
    require(!hasPendingConfigurationChanges(window),"Loading default Off hold dirtied configuration");
    hold->setText("31");require(!hold->hasAcceptableInput(),"Off hold accepted an out-of-range value");
    hold->setText("5.25");require(hold->hasAcceptableInput(),"Off hold rejected fractional seconds");
    selectData(type,"classic");QApplication::processEvents();require(!hold->isVisible(),"Off hold leaked into Classic");
    auto* classicHold=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_hold_seconds");
    require(hint->isVisible(),"Classic lost its script hint");
    selectData(hint,"cjk");
    classicHold->setText("7");
    selectData(type,"generated_gray");QApplication::processEvents();require(!hold->isVisible() && hint->isVisible(),"Reconstruction control visibility is incorrect");
    require(cadence->isVisible(),"Reconstruction needs an analysis cadence control");
    selectData(cadence,"every_frame");
    selectData(type,"black");QApplication::processEvents();require(!hold->isVisible() && hint->isVisible(),"Solid subtitle control visibility is incorrect");
    selectData(type,"off");QApplication::processEvents();require(hold->isVisible() && hold->text()=="5.25","Switching styles lost Off hold");
    require(!hint->isVisible() && hint->currentData().toString()=="cjk","Off must hide and preserve the subtitle hint");
    require(!cadence->isVisible() && cadence->currentData().toString()=="every_frame","Off must preserve the cadence choice");
    save(window);QApplication::processEvents();
    if(!qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES").isEmpty())
        window.grab().save(qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES")+QStringLiteral("/off-zoom-hold.png"));
    window.hide();ConfigEditorWindow reopened(path,0,true);
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.off_zoom_hold_seconds")->text()=="5.25","Off hold did not survive save and reopen");
    require(requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.subtitle_hold_seconds")->text()=="7","Off hold changed Classic's independent timer");
    require(requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.subtitle_script_hint")->currentData().toString()=="cjk","Hidden subtitle hint did not survive save and reopen");
    require(requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.subtitle_analysis_cadence")->currentData().toString()=="every_frame",
        "Subtitle cadence did not survive save and reopen");
    QFile saved(path);require(saved.open(QIODevice::ReadOnly),"Cannot read saved Off hold fixture");
    const auto content=saved.readAll();require(content.contains("# keep user comment") && content.contains("off_zoom_hold_seconds: 5.25"),"Off hold save lost settings or comments");
}

void testSubtitleSurroundFillRoundTrip()
{
    QTemporaryDir dir;const QString path=dir.filePath("VideoProcessor.cfg");
    QFile file(path);require(file.open(QIODevice::WriteOnly),"Cannot write fill fixture");
    file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n[vprenderer.subtitles.Moved]\ntype: generated_gray\n# preserve comment\n");file.close();
    // Settle existing profile migrations before testing the new optional field.
    { ConfigEditorWindow migrating(path,0,true);save(migrating); }
    ConfigEditorWindow window(path,0,true);
    auto* fill=requireControl<QComboBox>(window,"config.vprenderer.subtitles.cleanup_fill");
    require(fill->currentData().toString()=="mirror","Legacy default changed");
    require(!hasPendingConfigurationChanges(window),"Loading fill default dirtied config");
    selectData(fill,"surround");save(window);
    ConfigEditorWindow reopened(path,0,true);
    auto* restored=requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.cleanup_fill");
    require(restored->currentData().toString()=="surround","Surround fill did not persist");
    require(restored->currentText()=="Blend surrounding picture","User-facing fill label missing");
    require(readBytes(path).contains("# preserve comment"),"Saving fill removed user comment");
    selectData(restored,"stable_surround");save(reopened);
    ConfigEditorWindow stableReopened(path,0,true);
    auto* stable=requireControl<QComboBox>(stableReopened,"config.vprenderer.subtitles.cleanup_fill");
    require(stable->currentData().toString()=="stable_surround","Stable fill did not persist independently");
    require(stable->currentText()=="Stable blend surrounding picture","Stable fill label missing");
    selectData(stable,"surround");save(stableReopened);
    ConfigEditorWindow originalReopened(path,0,true);
    require(requireControl<QComboBox>(originalReopened,"config.vprenderer.subtitles.cleanup_fill")->currentData().toString()=="surround",
        "Original surround selection must remain available after stable fill");
    for(const auto& available:{"mirror","stretch","surround","stable_surround"})
        require(restored->findData(QString::fromUtf8(available))>=0,"Supported fill option disappeared");
    require(restored->count()==4 && restored->findData("temporal")<0,
        "Temporal is still offered as a reconstruction fill");
}

void testSubtitleRetiredTemporalFillPreservesSavedProfiles()
{
    for (const QByteArray legacy : {QByteArray("cleanup_fill: temporal\n"),
        QByteArray("cleanup_fill: TeMpOrAl\n"), QByteArray("temporal_fill: true\n")})
    {
        QTemporaryDir dir; const QString path=dir.filePath("VideoProcessor.cfg");
        QFile file(path); require(file.open(QIODevice::WriteOnly),"Cannot write legacy fill fixture");
        file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
            "[vprenderer.subtitles.Legacy]\ntype: generated_gray\n# keep legacy fill until explicitly changed\n");
        file.write(legacy);
        file.write("[vprenderer.subtitles.Inherited]\ntype: generated_gray\n");
        // The older boolean is local to this profile; explicit cleanup_fill
        // values use the normal default-profile inheritance path.
        if (legacy.startsWith("temporal_fill")) file.write(legacy);
        file.write("[vprenderer.subtitles.Modern]\ntype: generated_gray\ncleanup_fill: surround\n");
        file.close();
        { ConfigEditorWindow migrating(path,0,true); save(migrating); }
        const QByteArray settled=readBytes(path);
        ConfigEditorWindow window(path,0,true);
        auto* list=requireControl<QListWidget>(window,"config.vprenderer.subtitles.profiles");
        auto* fill=requireControl<QComboBox>(window,"config.vprenderer.subtitles.cleanup_fill");
        auto* view=qobject_cast<QListView*>(fill->view());
        require(view!=nullptr,"Fill popup is not a list view");
        const auto checkLegacy=[&] {
            require(fill->currentData().toString().compare("temporal",Qt::CaseInsensitive)==0,
                "Loading a saved temporal fill silently changed its value");
            const int current=fill->currentIndex();
            require(!(fill->model()->flags(fill->model()->index(current,0)) & Qt::ItemIsEnabled)
                && view->isRowHidden(current),"Retired fill can still be selected in the popup");
            require(fill->currentText()=="Saved legacy fill - choose a replacement",
                "Saved retired fill is not explained");
            require(fill->count()==5,"Legacy fill placeholders accumulated");
            for (const auto* value : {"mirror","stretch","surround","stable_surround"}) {
                const int index=fill->findData(value);
                require(index>=0 && !view->isRowHidden(index) &&
                    (fill->model()->flags(fill->model()->index(index,0)) & Qt::ItemIsEnabled),
                    "Supported fill is hidden or disabled");
            }
        };
        checkLegacy();
        for (int repeat=0;repeat<3;++repeat) {
            list->setCurrentRow(1); checkLegacy();
            list->setCurrentRow(2);
            require(fill->count()==4 && fill->currentData().toString()=="surround",
                "Legacy placeholder leaked into another profile");
            list->setCurrentRow(0); checkLegacy();
        }
        require(!hasPendingConfigurationChanges(window),
            "Inspecting legacy fill dirtied settings");
        require(readBytes(path)==settled,"Inspecting legacy fill rewrote settings");
        requireControl<QLineEdit>(window,"config.vprenderer.subtitles.subtitle_generated_gray_blur_px")->setText("4");
        save(window);
        require(readBytes(path).replace("\r\n","\n").contains(legacy) &&
            readBytes(path).contains("# keep legacy fill until explicitly changed"),
            "An unrelated edit changed the saved legacy fill or comment");
        for (const auto* replacement : {"mirror","stretch","surround","stable_surround"}) {
            selectData(fill,replacement); save(window);
            ConfigEditorWindow reopened(path,0,true);
            auto* restored=requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.cleanup_fill");
            require(restored->count()==4 && restored->currentData().toString()==replacement,
                "Explicit replacement fill did not survive save/reopen");
        }
    }
}

void testNativeDisplayPolicyRoundTrip()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot write native display fixture");
    file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: always\n"
        "[output_display.Default]\nmonitor: EPSON PJ\nmode_policy: auto\n"
        "restore_previous_mode: true\nallowed_modes: 2560x1440p75\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    const char* nativeKey = "config.output_display.mode_policy.native";
    ConfigEditorWindow fresh(dir.filePath("fresh.cfg"), 0, true);
    require(requireControl<QAbstractButton>(fresh, nativeKey)->isChecked() &&
        requireControl<QComboBox>(fresh, "config.output_display.fullscreen_presentation")
            ->currentData() == "prefer_independent", "New displays must default to Automatic and Prefer Independent Flip");
    auto* nativeMode = requireControl<QAbstractButton>(window, nativeKey);
    auto* advanced = requireControl<QAbstractButton>(window, "config.output_display.mode_policy.advanced");
    auto* policy = requireControl<QComboBox>(window, "config.output_display.mode_policy");
    auto* modes = requireControl<QListWidget>(window, "config.output_display.allowed_modes");
    auto* flip = requireControl<QComboBox>(window, "config.output_display.fullscreen_presentation");
    auto* every = requireControl<QCheckBox>(window, "config.general.present_every_vsync");
    window.selectPage(22);
    window.show();
    QCoreApplication::processEvents();
    require(advanced->isChecked() && policy->currentData() == "auto" && policy->isVisible() &&
        !modes->isVisible(), "Legacy auto must keep desktop resolution under Advanced");
    policy->setCurrentIndex(policy->findData("advanced"));
    require(modes->isVisible() && modes->count() == 1, "Custom mode list was lost");
    auto* preview = requireControl<QGroupBox>(window, "config.output_display.selection_preview");
    require(preview->isVisible() && preview->title().contains("without FilmFI") &&
        nativeMode->toolTip().contains("FilmFI") && modes->accessibleDescription().contains("FilmFI"),
        "Display settings must distinguish ordinary preview from FilmFI refresh requests");
    flip->setCurrentIndex(flip->findData("windows_managed"));
    every->setChecked(true);
    nativeMode->setChecked(true);
    require(nativeMode->text() == "Automatic" && !policy->isVisible() && !modes->isVisible() &&
        !flip->isVisible() && !every->isVisible(), "Automatic must hide advanced display controls");
    advanced->setChecked(true);
    require(policy->currentData() == "native" && flip->isVisible() && every->isVisible() &&
        !modes->isVisible(), "Opening Advanced changed native resolution");
    require(flip->currentData() == "windows_managed" && every->isChecked(),
        "Automatic changed presentation preferences");
    nativeMode->setChecked(true);
    save(window);
    ConfigEditorWindow reopened(path, 0, true);
    require(requireControl<QAbstractButton>(reopened, nativeKey)->isChecked(),
        "Presentation preferences changed the reopened resolution mode");
    requireControl<QAbstractButton>(reopened, "config.output_display.mode_policy.advanced")->setChecked(true);
    require(requireControl<QComboBox>(reopened, "config.output_display.fullscreen_presentation")
            ->currentData() == "windows_managed" &&
        requireControl<QCheckBox>(reopened, "config.general.present_every_vsync")->isChecked() &&
        requireControl<QComboBox>(reopened, "config.output_display.mode_policy")->currentData() == "native",
        "Reopening Advanced lost the stored resolution or presentation preferences");
    require(file.open(QIODevice::ReadOnly), "Cannot read native display result");
    const auto saved = file.readAll();
    require(saved.contains("mode_policy: native") && saved.contains("monitor: EPSON PJ") &&
        saved.contains("allowed_modes: 2560x1440p75"), "Native mode changed other display settings");
}

void testDisplayProfileDefaultsAndInheritance()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot write legacy Display fixture");
    file.write("[general]\nrenderer: VP Renderer\nfullscreen_monitor_name: EPSON PJ\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* list = requireControl<QListWidget>(window, "config.output_display.profiles");
    auto* policy = requireControl<QComboBox>(window, "config.output_display.mode_policy");
    auto* flip = requireControl<QComboBox>(window, "config.output_display.fullscreen_presentation");
    auto* automatic = requireControl<QAbstractButton>(window, "config.output_display.mode_policy.native");
    require(list->count() == 1 && !automatic->isChecked() && policy->currentData() == "auto",
        "Existing settings without a Display profile must keep desktop resolution");
    flip->setCurrentIndex(flip->findData("windows_managed"));
    requireControl<QPushButton>(window, "config.output_display.add_profile")->click();
    require(list->count() == 2 && automatic->isChecked() && policy->currentData() == "native" &&
        flip->currentData() == "prefer_independent", "A new Display profile inherited legacy policies");
    save(window);
    ConfigEditorWindow reopened(path, 0, true);
    list = requireControl<QListWidget>(reopened, "config.output_display.profiles");
    policy = requireControl<QComboBox>(reopened, "config.output_display.mode_policy");
    flip = requireControl<QComboBox>(reopened, "config.output_display.fullscreen_presentation");
    list->setCurrentRow(0);
    require(policy->currentData() == "auto" && flip->currentData() == "windows_managed" &&
        requireControl<QComboBox>(reopened, "config.output_display.monitor")->currentData() == "EPSON PJ",
        "Adding a profile changed the original resolution, monitor or flip preference");
    list->setCurrentRow(1);
    require(policy->currentData() == "native" && flip->currentData() == "prefer_independent" &&
        requireControl<QComboBox>(reopened, "config.output_display.monitor")->currentData() == "EPSON PJ",
        "The new profile lost its defaults or inherited monitor");
}

void testQueueDepthLegacyFallback()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot write old queue fixture");
    file.write("[general]\nrenderer: VP Renderer\npresentation_queue_depth: 3\noptimize_startup_delay: false\n"
        "[queue.Normal]\nqueue_size: 8\n[queue.Fast]\nqueue_size: 12\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* depth = requireControl<QSpinBox>(window, "config.queue.presentation_queue_depth");
    auto* list = requireControl<QListWidget>(window, "config.queue.profiles");
    require(depth->value()==3, "Missing legacy presentation depth");
    list->setCurrentRow(1);
    require(depth->value()==3, "Unset Queue profile lost legacy fallback");
    require(!requireControl<QCheckBox>(window, "config.queue.optimize_startup_delay")->isChecked(),
        "Old global startup opt-out was lost");
    auto* correction = requireControl<QCheckBox>(window, "config.queue.correct_presentation_delay");
    require(!correction->isChecked(), "Old global opt-out was lost on presentation changes");
    correction->setChecked(true);
    depth->setValue(7);
    save(window);
    ConfigEditorWindow reopened(path, 0, true);
    list = requireControl<QListWidget>(reopened, "config.queue.profiles");
    depth = requireControl<QSpinBox>(reopened, "config.queue.presentation_queue_depth");
    list->setCurrentRow(0);
    require(depth->value()==3, "Profile edit changed the old fallback");
    correction = requireControl<QCheckBox>(reopened, "config.queue.correct_presentation_delay");
    require(!correction->isChecked(), "Override changed the legacy fallback on another queue");
    list->setCurrentRow(1);
    require(depth->value()==7, "Per-profile override did not win over [general]");
    require(correction->isChecked() &&
        !requireControl<QCheckBox>(reopened, "config.queue.optimize_startup_delay")->isChecked(),
        "Per-profile delay override did not persist independently");
}

void testDisplayRefreshPresentationDefaultAndRoundTrip()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "Cannot write display refresh fixture");
    file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
        "# Preserve this display preference comment\n"
        "[queue.Film]\nqueue_size: 8\nlead_frames: 3\nstartup_preroll_frames: 4\n"
        "reset_after_render_restart_seconds: 7\nreset_queue_too_large_percent: 85\n"
        "[queue.Fast]\nqueue_size: 16\npresentation_queue_depth: 5\n"
        "[output_display.Default]\nmonitor: auto\nmode_policy: auto\nrestore_previous_mode: true\n"
        "[output_display.Other]\nmonitor: auto\n");
    file.close();
    ConfigEditorWindow window(path, 0, true);
    auto* refresh = requireControl<QCheckBox>(window, "config.general.present_every_vsync");
    auto* optimize = requireControl<QCheckBox>(window, "config.queue.optimize_startup_delay");
    require(optimize->isChecked() && optimize->toolTip().contains("Audio"), "Missing default-on startup setting");
    auto* correction = requireControl<QCheckBox>(window, "config.queue.correct_presentation_delay");
    require(correction->isChecked(), "Presentation correction must default on");
    optimize->setChecked(false);
    require(!refresh->isChecked(), "Every-refresh presentation must be off for existing configurations");
    require(refresh->text() == "Present on every display refresh", "Display control has an unexpected label");
    require(refresh->toolTip().contains("VP Renderer only"), "Display presentation scope is not explained");
    window.selectPage(1);
    window.show();
    QCoreApplication::processEvents();
    auto* depth = requireControl<QSpinBox>(window, "config.queue.presentation_queue_depth");
    require(depth->isVisible() && depth->isEnabled() && !refresh->isVisible(),
        "Presentation depth must be editable on Queue");
    auto* delay = requireControl<QSpinBox>(window, "config.queue.expected_delay_ms");
    require(delay->isVisible() && delay->isEnabled() && delay->minimum()==0 && delay->maximum()==2000 &&
        delay->value()==0 && delay->specialValueText()=="Auto" &&
        requireControl<QLabel>(window,"config.queue.expected_delay_ms.unit")->text()=="ms",
        "Expected video delay must default to Auto on Queue and use milliseconds");
    window.selectPage(22);
    QCoreApplication::processEvents();
    require(refresh->isVisible() && !depth->isVisible() &&
        window.findChildren<QSpinBox*>("config.queue.presentation_queue_depth").size() == 1,
        "Display must keep every-refresh presentation without a duplicate depth control");
    auto* flip = requireControl<QComboBox>(window, "config.output_display.fullscreen_presentation");
    require(flip->isVisible() && flip->count()==2 && flip->currentData()=="prefer_independent",
        "Display must default to Prefer Independent Flip");
    for (auto* p = flip->parentWidget(); p; p = p->parentWidget())
        if (auto* scroll = qobject_cast<QScrollArea*>(p)) {
            scroll->ensureWidgetVisible(flip, 0, 105);
            break;
        }
    QCoreApplication::processEvents();
    require(!flip->visibleRegion().isEmpty() && flip->fontMetrics().horizontalAdvance(flip->currentText()) + 24 <= flip->width(),
        "Fullscreen preference is clipped");
    const auto images = qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if (!images.isEmpty())
        require(window.grab().save(QDir(images).filePath("display-queue.png")), "Cannot capture Display controls");
    auto* displays = requireControl<QListWidget>(window, "config.output_display.profiles");
    flip->setCurrentIndex(flip->findData("windows_managed"));
    displays->setCurrentRow(1);
    require(flip->currentData()=="prefer_independent", "Fullscreen preference leaked to another display");
    displays->setCurrentRow(0);
    require(depth->value()==2 && depth->minimum()==1 && depth->maximum()==8,"Presentation depth defaults/bounds changed");
    auto* profiles = requireControl<QListWidget>(window, "config.queue.profiles");
    depth->setValue(4);
    delay->setValue(225);
    profiles->setCurrentRow(1);
    require(delay->value()==0, "A second queue inherited a delay for another rate");
    delay->setValue(115);
    require(depth->value()==5, "Changing the default overwrote the selected profile");
    require(optimize->isChecked() && correction->isChecked(), "First queue opt-out leaked to another queue");
    correction->setChecked(false);
    depth->setValue(1);
    profiles->setCurrentRow(0);
    require(depth->value()==4, "Queue depth edit leaked between profiles");
    require(delay->value()==225, "Expected delay edit leaked between queue profiles");
    require(!optimize->isChecked() && correction->isChecked(), "Delay checkboxes leaked between profiles");
    require(!refresh->isChecked(),"Depth edit enabled every-refresh presentation");
    refresh->setChecked(true);
    save(window);
    ConfigEditorWindow reopened(path, 0, true);
    require(!requireControl<QCheckBox>(reopened, "config.queue.optimize_startup_delay")->isChecked(),
        "Startup optimization opt-out did not persist");
    correction = requireControl<QCheckBox>(reopened, "config.queue.correct_presentation_delay");
    require(correction->isChecked(), "Presentation correction default did not persist");
    flip = requireControl<QComboBox>(reopened, "config.output_display.fullscreen_presentation");
    require(flip->currentData()=="windows_managed", "Windows managed did not persist");
    requireControl<QListWidget>(reopened, "config.output_display.profiles")->setCurrentRow(1);
    require(flip->currentData()=="prefer_independent", "Other display lost its default on reload");
    require(requireControl<QCheckBox>(reopened, "config.general.present_every_vsync")->isChecked(),
        "Every-refresh presentation did not persist");
    require(requireControl<QSpinBox>(reopened,"config.queue.presentation_queue_depth")->value()==4,
        "Presentation depth did not persist");
    delay = requireControl<QSpinBox>(reopened,"config.queue.expected_delay_ms");
    require(delay->value()==225, "Preferred film delay did not persist");
    requireControl<QListWidget>(reopened,"config.queue.profiles")->setCurrentRow(1);
    require(delay->value()==115, "Preferred fast queue delay did not persist");
    require(requireControl<QSpinBox>(reopened,"config.queue.presentation_queue_depth")->value()==1,
        "Second queue profile lost its presentation depth");
    require(!correction->isChecked() &&
        requireControl<QCheckBox>(reopened, "config.queue.optimize_startup_delay")->isChecked(),
        "Second queue lost its independent delay settings");
    require(file.open(QIODevice::ReadOnly), "Cannot read display refresh result");
    const auto saved=file.readAll();
    require(saved.contains("# Preserve this display preference comment"), "Display edit lost an existing comment");
    require(saved.count("presentation_queue_depth:")==2 && saved.contains("lead_frames: 3") &&
        saved.contains("startup_preroll_frames: 4") && saved.contains("reset_after_render_restart_seconds: 7") &&
        saved.contains("reset_queue_too_large_percent: 85"), "Hidden settings were rewritten by Queue edits");
}

void testSubtitleBackgroundShapeRoundTripAndVisibility()
{
    QTemporaryDir dir;const QString path=dir.filePath("VideoProcessor.cfg");
    QFile file(path);require(file.open(QIODevice::WriteOnly),"Cannot write subtitle shape fixture");
    // Avoid unrelated refresh-rate and output-display migrations in this clean fixture.
    file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
        "[output_display.Default]\nmonitor: auto\nmode_policy: auto\nrestore_previous_mode: true\n"
        "[vprenderer.subtitles.Moved]\ntype: generated_gray\n");file.close();
    ConfigEditorWindow window(path,0,true);window.show();window.selectPage(19);QApplication::processEvents();
    auto* type=requireControl<QComboBox>(window,"config.vprenderer.subtitles.type");
    auto* rounded=requireControl<QCheckBox>(window,"config.vprenderer.subtitles.rounded_corners");
    auto* edge=requireControl<QComboBox>(window,"config.vprenderer.subtitles.background_edge");
    require(rounded->isChecked() && edge->currentData().toString()=="extend","Shape defaults changed existing rounded extended behavior");
    auto* guard=requireControl<QCheckBox>(window,"config.vprenderer.subtitles.background_sanity_guard");
    require(guard->isChecked(),"Background guard must default on");
    require(!window.findChild<QLineEdit*>("config.vprenderer.subtitles.background_fallback_top_pixels") &&
        !window.findChild<QLineEdit*>("config.vprenderer.subtitles.background_fallback_side_pixels"),"Internal fallback padding must not expose user controls");
    require(!hasPendingConfigurationChanges(window),(QStringLiteral("Loading shape defaults dirtied configuration: summary=%1; status=%2")
        .arg(requireControl<QLabel>(window,"configurationEffectSummary")->text(),
            requireControl<QLabel>(window,"configurationStatus")->text()).toStdString()).c_str());
    rounded->setChecked(false);selectData(edge,"float");
    guard->setChecked(false);
    for(const auto& style:{"black","classic","off","generated_gray"}) {
        selectData(type,style);QApplication::processEvents();
        const bool moved=QString(style)=="black" || QString(style)=="generated_gray";
        require(rounded->isVisible()==moved && edge->isVisible()==moved,"Shape controls must only show for moved styles");
        require(guard->isVisible()==moved,"Background guard must only show for moved styles");
        require(!rounded->isChecked() && edge->currentData().toString()=="float","Style switch lost shape selection");
    }
    selectData(type,"black");save(window);
    ConfigEditorWindow reopened(path,0,true);
    require(!requireControl<QCheckBox>(reopened,"config.vprenderer.subtitles.rounded_corners")->isChecked(),"Square corners did not persist");
    require(!requireControl<QCheckBox>(reopened,"config.vprenderer.subtitles.background_sanity_guard")->isChecked(),"Background guard did not persist");
    require(!reopened.findChild<QLineEdit*>("config.vprenderer.subtitles.background_fallback_top_pixels") &&
        !reopened.findChild<QLineEdit*>("config.vprenderer.subtitles.background_fallback_side_pixels"),"Reopening exposed internal padding controls");
    require(requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.background_edge")->currentData().toString()=="float","Float did not persist");
    requireControl<QCheckBox>(reopened,"config.vprenderer.subtitles.rounded_corners")->setChecked(true);
    selectData(requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.background_edge"),"extend");save(reopened);
    ConfigEditorWindow restored(path,0,true);
    require(requireControl<QCheckBox>(restored,"config.vprenderer.subtitles.rounded_corners")->isChecked() && requireControl<QComboBox>(restored,"config.vprenderer.subtitles.background_edge")->currentData().toString()=="extend","Restored shape did not persist");
}

void testSubtitleTextSizeReductionRoundTripAndStyleVisibility()
{
    QTemporaryDir dir;
    const QString path=dir.filePath("VideoProcessor.cfg");
    QFile file(path); require(file.open(QIODevice::WriteOnly),"Cannot write subtitle text size fixture");
    file.write("[general]\nrenderer: VP Renderer\n"
        "[vprenderer.subtitles.Moved]\ntype: generated_gray\n");file.close();
    ConfigEditorWindow window(path,0,true);
    window.show();
    requireControl<QStackedWidget>(window,"settingsPages")->setCurrentIndex(19);
    QApplication::processEvents();
    auto* type=requireControl<QComboBox>(window,"config.vprenderer.subtitles.type");
    auto* reduction=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.text_reduction_percent");
    require(reduction->isVisible() && reduction->text()=="0",
        "Moved text size must default to no reduction");
    require(reduction->toolTip().contains("0% keeps") && reduction->toolTip().contains("25%"),
        "Text size help must explain unchanged and minimum sizes");
    for(const auto& input:{QStringLiteral("-1"),QStringLiteral("76"),QStringLiteral("12.5")}) {
        reduction->setText(input);
        require(!reduction->hasAcceptableInput(),"Text size accepts a value outside integer 0-75 percent");
    }
    reduction->setText("75");
    require(reduction->hasAcceptableInput(),"Text size rejects the 75 percent reduction endpoint");
    for(const auto& style:{QStringLiteral("black"),QStringLiteral("classic"),QStringLiteral("off"),QStringLiteral("generated_gray")}) {
        type->setCurrentIndex(type->findData(style));QApplication::processEvents();
        const bool moved=style=="black" || style=="generated_gray";
        require(reduction->isVisible()==moved,"Text size visibility does not match moved subtitle styles");
        require(reduction->text()=="75","Switching subtitle styles discarded text size");
    }
    type->setCurrentIndex(type->findData("black"));
    save(window);
    ConfigEditorWindow reopened(path,0,true);
    auto* reopenedType=requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.type");
    auto* reopenedReduction=requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.text_reduction_percent");
    require(reopenedType->currentData().toString()=="black" && reopenedReduction->text()=="75",
        "Solid text size reduction did not survive save/reopen");
    reopenedType->setCurrentIndex(reopenedType->findData("generated_gray"));
    reopenedReduction->setText("0");
    require(reopenedReduction->hasAcceptableInput(),"Text size rejects no reduction");
    save(reopened);
    ConfigEditorWindow unchanged(path,0,true);
    require(requireControl<QComboBox>(unchanged,"config.vprenderer.subtitles.type")->currentData().toString()=="generated_gray" &&
        requireControl<QLineEdit>(unchanged,"config.vprenderer.subtitles.text_reduction_percent")->text()=="0",
        "Explicit zero text size reduction did not survive save/reopen");
}

void testSubtitleHdrLegacyFallbackAndSharedModes()
{
    QTemporaryDir dir;const QString path=dir.filePath("VideoProcessor.cfg");
    const QByteArray fixture="[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
        "[output_display.Default]\nmonitor: auto\nmode_policy: auto\nrestore_previous_mode: true\n"
        "[vprenderer.zoom.First]\nautomatic_crop: true\nhdr_peak_analysis_picture_only: true\n"
        "hdr_peak_analysis_motion_compensation: false\nhdr_peak_analysis_height_percent: 68\n"
        "hdr_peak_analysis_position: bottom\n# keep the legacy owner until edited\n"
        "[vprenderer.zoom.Second]\nhdr_peak_analysis_picture_only: false\nhdr_peak_analysis_motion_compensation: true\n"
        "hdr_peak_analysis_height_percent: 80\nhdr_peak_analysis_position: top\n"
        "[vprenderer.subtitles.First]\ntype: classic\n";
    QFile file(path);require(file.open(QIODevice::WriteOnly),"Cannot write HDR fallback fixture");file.write(fixture);file.close();
    ConfigEditorWindow window(path,0,true);window.show();window.selectPage(19);QApplication::processEvents();
    auto* section=requireControl<QToolButton>(window,"subtitleSection.hdr_analysis");section->click();
    auto* mode=requireControl<QComboBox>(window,"config.vprenderer.subtitles.hdr_peak_analysis_mode");
    auto* height=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.hdr_peak_analysis_height_percent");
    auto* position=requireControl<QComboBox>(window,"config.vprenderer.subtitles.hdr_peak_analysis_position");
    require(mode->currentData().toString()=="fixed" && height->text()=="68" && position->currentData().toString()=="bottom","Subtitle controls did not preserve legacy HDR settings");
    require(!hasPendingConfigurationChanges(window),(QStringLiteral("Loading inherited HDR settings dirtied the profile: summary=%1; status=%2")
        .arg(requireControl<QLabel>(window,"configurationEffectSummary")->text(),
            requireControl<QLabel>(window,"configurationStatus")->text()).toStdString()).c_str());
    require(readBytes(path)==fixture,"Merely opening Subtitle HDR controls rewrote the old configuration");
    window.setActiveProfileStatusForTesting({}, {}, {}, {}, {}, false,"vprenderer.zoom.Second",{}, {},"vprenderer.subtitles.First");
    require(mode->currentData().toString()=="automatic" && height->text()=="80" && position->currentData().toString()=="top","Live Zoom switch did not refresh inherited Subtitle HDR values");
    require(!hasPendingConfigurationChanges(window),"Refreshing inherited HDR settings wrote overrides");
    selectData(mode,"fixed");height->setText("77");
    auto* offset=requireControl<QLineEdit>(window,"config.vprenderer.subtitles.offset_pixels");offset->setText("29");
    window.setActiveProfileStatusForTesting({}, {}, {}, {}, {}, false,"vprenderer.zoom.First",{}, {},"vprenderer.subtitles.First");
    require(mode->currentData().toString()=="fixed" && height->text()=="77" && offset->text()=="29","Live fallback refresh overwrote pending Subtitle edits");
    require(position->currentData().toString()=="bottom","Still-inherited HDR field did not follow changed legacy owner");
    auto* type=requireControl<QComboBox>(window,"config.vprenderer.subtitles.type");
    for(const auto& style:{"classic","generated_gray","black"}) {
        selectData(type,style);QApplication::processEvents();
        require(mode->isVisible() && height->isVisible() && mode->currentData().toString()=="fixed","HDR protection became Classic-only or was reset by switching subtitle style");
    }
    selectData(mode,"automatic");save(window);
    const auto saved=readBytes(path);
    require(saved.contains("# keep the legacy owner until edited") && saved.contains("hdr_peak_analysis_height_percent: 68"),"Legacy values/comments lost");
    ConfigEditorWindow reopened(path,0,true);
    require(requireControl<QComboBox>(reopened,"config.vprenderer.subtitles.hdr_peak_analysis_mode")->currentData().toString()=="automatic","Subtitle Smart override did not survive a legacy Percentage setting");
    require(!requireControl<QLineEdit>(reopened,"config.vprenderer.subtitles.hdr_peak_analysis_height_percent")->isEnabled(),"Percentage controls enabled during Smart mode");
}

void testConcreteVideoChoicesAndCanonicalScaling()
{
    QTemporaryDir directory;
    const QString path=copyFixture(directory);
    QFile file(path);require(file.open(QIODevice::Append),"Cannot add choice fixture");
    file.write("\n[vprenderer.scaling.Default]\nupscaler: ewa_lanczossharp\ndownscaler: hermite\nsigmoid: on\ndithering: blue_noise\nchroma_upscaler: bicubic\n[vprenderer.motion.Default]\nsmooth_motion: auto\nframe_mixer: oversample\ndeinterlace: auto\ndeinterlace_algorithm: bwdif\n"
               "[vprenderer.motion.Child]\nlabel: Child\n");file.close();
    const auto original=readBytes(path);
    ConfigEditorWindow window(path,0,true);
    require(!window.findChild<QComboBox*>("config.vprenderer.upscaler"),"Rendering still has duplicate Upscaler");
    require(!window.findChild<QComboBox*>("config.vprenderer.downscaler"),"Rendering still has duplicate Downscaler");
    require(!window.findChild<QComboBox*>("config.vprenderer.sigmoid"),"Rendering still has duplicate Sigmoid");
    for(const char* key:{"dithering","deband_strength","display_bit_depth"})
        require(!window.findChild<QComboBox*>(QString("config.vprenderer.")+key),"Tone Mapping still has a processing override");
    window.selectPage(17);window.resize(1200,900);window.show();QApplication::processEvents();
    auto* combined=requireControl<QToolButton>(window,"rendererSection.scaling");
    require(combined->text()=="Scaling","Scaling section is not combined");combined->setChecked(true);
    require(!window.findChild<QToolButton*>("rendererSection.chromaScaling"),"Separate Chroma accordion remains");
    require(!window.findChild<QToolButton*>("rendererSection.processingOverrides"),"Processing overrides remains on Tone Mapping");
    require(requireControl<QToolButton>(window,"rendererSection.debandingDithering")->text()=="Debanding / Dithering","Debanding heading is not readable");
    require(requireControl<QComboBox>(window,"config.vprenderer.scaling.chroma_upscaler")->isVisible(),"Chroma algorithm is hidden");
    auto* dither=requireControl<QComboBox>(window,"config.vprenderer.scaling.dithering");
    QStringList offered;
    for(int i=0;i<dither->count();++i) {
        auto* view=qobject_cast<QListView*>(dither->view());
        if(view&&!view->isRowHidden(i))offered<<dither->itemData(i).toString();
    }
    require(offered==QStringList({"blue_noise","ordered_fixed","white_noise","off"}), (QStringLiteral("Dithering menu: ")+offered.join(",")).toStdString().c_str());
    auto* scaler=requireControl<QComboBox>(window,"config.vprenderer.scaling.upscaler");
    require(scaler->findData("ewa_lanczos4sharpest")<scaler->findData("ewa_lanczossharp"),"Quality order was coupled to default selection");
    window.selectPage(21);QApplication::processEvents();
    auto* profiles=requireControl<QListWidget>(window,"config.vprenderer.motion.profiles");profiles->setCurrentRow(1);
    auto* mixer=requireControl<QComboBox>(window,"config.vprenderer.motion.frame_mixer");
    require(mixer->currentData()=="oversample"&&mixer->currentText()=="Oversample (default)","Inherited default is not the actual mixer selection");
    require(requireControl<QComboBox>(window,"config.vprenderer.motion.deinterlace_algorithm")->currentText()=="BWDIF","Inherited algorithm is not correctly named");
    require(requireControl<QComboBox>(window,"config.vprenderer.motion.deinterlace")->currentText()=="Interlaced input only","Automatic deinterlacing policy was lost");
    require(mixer->findText("Linear")>=0&&mixer->findText("Cubic")<0&&mixer->findData("mitchell_clamp")>=0,"Mixer labels or Clamped Mitchell are missing");
    require(readBytes(path)==original,"Viewing concrete defaults wrote the configuration");
    selectData(mixer,"hermite");
    auto* reset=requireControl<QPushButton>(window,"config.vprenderer.motion.frame_mixer.reset_override");
    require(reset->isEnabled(),"Explicit edit cannot be reset");reset->click();
    require(mixer->currentData()=="oversample","Reset did not restore inherited mixer");
    profiles->setCurrentRow(0);profiles->setCurrentRow(1);
    require(mixer->currentData()=="oversample","Revisiting a profile lost its concrete inherited mixer");
    auto* generalConversion=requireControl<QComboBox>(window,"config.general.video_conversion");
    require(generalConversion->count()==2&&generalConversion->itemText(0)=="Disabled","Video conversion repeats its default option");
    const QString legacyPath=directory.filePath("legacy-cubic.cfg");
    QFile legacyFile(legacyPath);require(legacyFile.open(QIODevice::WriteOnly),"Cannot create legacy mixer fixture");
    const QByteArray legacyBytes="[vprenderer.motion.Default]\nframe_mixer: cubic\n";
    legacyFile.write(legacyBytes);legacyFile.close();
    ConfigEditorWindow legacyWindow(legacyPath,0,true);
    auto* legacyMixer=requireControl<QComboBox>(legacyWindow,"config.vprenderer.motion.frame_mixer");
    require(legacyMixer->currentIndex()<0&&legacyMixer->placeholderText().contains("Cubic (no mixing)"),"Legacy Cubic was silently replaced or offered as supported");
    require(readBytes(legacyPath)==legacyBytes,"Loading legacy Cubic changed the saved config");
    const QString images=qEnvironmentVariable("VP_CHOICE_SCREENSHOTS");
    if(!images.isEmpty()){
        QDir().mkpath(images);window.grab().save(images+"/motion.png");
        window.selectPage(17);requireControl<QToolButton>(window,"rendererSection.debandingDithering")->setChecked(true);QApplication::processEvents();window.grab().save(images+"/scaling.png");
        combined->parentWidget()->grab().save(images+"/scaling-section.png");
        requireControl<QToolButton>(window,"rendererSection.debandingDithering")->parentWidget()->grab().save(images+"/debanding-dithering-section.png");
        window.selectPage(2);QApplication::processEvents();window.grab().save(images+"/tone-basic.png");
        requireControl<QAbstractButton>(window,"workspaceAdvancedToggle")->click();QApplication::processEvents();window.grab().save(images+"/tone-advanced.png");
    }
}

void testMotionFilmFiSwitch()
{
    QTemporaryDir directory;
    const QString path=directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly),"Cannot add motion fixture");
    file.write("[general]\nswitch_refresh_rate: always\n"
               "[vprenderer.motion.Movies]\nlabel: Movies\nfilmfi: true\nfilmfi_strength: 60\n"
               "filmfi_refresh_rate: prefer_2x\nsmooth_motion: auto\nframe_mixer: linear\n"
               "[vprenderer.motion.Sports]\nlabel: Sports\nfilmfi: true\nfilmfi_sports: true\n"
               "filmfi_sports_fps: 60\nfilmfi_sports_mode: native_ultra\nfilmfi_strength: 100\n"
               "[vprenderer.motion.Original]\nlabel: Original\nfilmfi: false\nsmooth_motion: off\n");
    file.close();
    ConfigEditorWindow window(path,0,true);
    window.resize(1280,980);window.selectPage(21);window.show();QApplication::processEvents();
    const auto images=qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    auto* list=requireControl<QListWidget>(window,"config.vprenderer.motion.profiles");
    list->setCurrentRow(0);
    auto* editor=static_cast<FilmFiModeEditor*>(requireControl<QWidget>(window,"filmfi.modeEditor"));
    editor->setInventory({{3840,2160,{50,1}},{3840,2160,{60,1}},{3840,2160,{60000,1001}}},{},false,QSize(3840,2160),true,"always");
    window.setActiveProfileSectionsForTesting({list->item(0)->data(Qt::UserRole).toString()});
    auto* on=requireControl<QPushButton>(window,"config.motion.filmfi.on");
    auto* off=requireControl<QPushButton>(window,"config.motion.filmfi.off");
    auto* smooth=requireControl<QComboBox>(window,"config.vprenderer.motion.smooth_motion");
    auto shot=[&](const QString& name,const QString& status){
        window.setMotionPlaybackForTesting(status);
        QApplication::processEvents();
        if(!images.isEmpty())window.grab().save(images+"/"+name+".png");
    };
    require(on->isChecked() && !off->isChecked() && smooth->currentText()=="Smooth Motion Auto","Incorrect inherited switch state");
    shot("FilmFI-On",QStringLiteral("FilmFI active \u00b7 23.976 fps \u2192 59.94 Hz \u00b7 Film \u00b7 60% strength"));
    off->click();
    require(!on->isChecked() && off->isChecked() && smooth->currentData()=="auto" &&
        !editor->isVisible(),"Turning FilmFI off lost the saved fallback");
    save(window);
    shot("FilmFI-Off",QStringLiteral("Smooth Motion active \u00b7 23.976 fps \u2192 59.94 Hz"));
    ConfigFile saved;
    require(saved.Load(path.toStdString(),ConfigFile::ReadPolicy::Fresh),"Cannot reload switch");
    MotionConfig::Settings m;
    MotionConfig::Read(saved,"vprenderer.motion.movies",m);
    require(!m.filmFi && m.smoothMotion=="auto" && m.mixer=="linear" && m.filmFiRefreshRate=="prefer_2x",
        "The FilmFI switch changed saved fallback or refresh settings");
    on->click();
    require(on->isChecked() && smooth->currentData()=="auto","Re-enabling FilmFI lost fallback");
    list->setCurrentRow(2);
    require(off->isChecked() && smooth->currentData()=="off","Original profile did not restore Off");
    list->setCurrentRow(1);
    require(on->isChecked(),"Sports profile did not restore On");
}

void testMotionPreviewWithLivePlayback()
{
    QTemporaryDir directory;
    const QString path=directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly),"Cannot add motion preview fixture");
    file.write("[general]\nswitch_refresh_rate: always\n"
        "[vprenderer.motion.Movies]\nlabel: FilmFI\nfilmfi: true\nfilmfi_strength: 60\n"
        "filmfi_refresh_rate: prefer_2x\nsmooth_motion: off\ncycle_shortcut: Ctrl+Alt+M\n"
        "[vprenderer.motion.Auto]\nlabel: Auto\nfilmfi: false\nsmooth_motion: auto\ncycle_shortcut: Ctrl+Alt+M\n"
        "[vprenderer.motion.Ultra]\nlabel: Native 60 Ultra\nfilmfi: true\nfilmfi_sports: true\n"
        "filmfi_sports_fps: 60\nfilmfi_sports_mode: native_ultra\nfilmfi_strength: 100\ncycle_shortcut: Ctrl+Shift+M\n"
        "[vprenderer.motion.Original]\nlabel: Original\nfilmfi: false\nsmooth_motion: off\ncycle_shortcut: Ctrl+Shift+M\n"
        "[vprenderer.motion.Five]\nlabel: Five\nfilmfi: true\ncycle_shortcut: Ctrl+Shift+M\n");
    file.close();
    const auto original=readBytes(path);
    ConfigEditorWindow window(path,0,true);
    window.resize(1280,980);window.selectPage(21);window.show();QApplication::processEvents();
    auto* list=requireControl<QListWidget>(window,"config.vprenderer.motion.profiles");
    auto* modes=static_cast<FilmFiModeEditor*>(requireControl<QWidget>(window,"filmfi.modeEditor"));
    auto* input=requireControl<QComboBox>(window,"config.motion.previewInput");
    auto* preview=requireControl<QLabel>(window,"config.motion.previewResult");
    auto* cycles=requireControl<QPushButton>(window,"config.motion.cycle");
    auto* here=requireControl<QPushButton>(window,"config.motion.previewCycle");
    auto* display=requireControl<QPushButton>(window,"config.motion.display");
    auto* off=requireControl<QPushButton>(window,"config.motion.filmfi.off");
    auto* help=requireControl<QLabel>(window,"config.motion.processingHelp");
    auto* pages=requireControl<QStackedWidget>(window,"settingsPages");
    auto* live=pages->currentWidget()->findChild<QLabel*>("pageDescription");
    const auto shot=[&](const QString& title) {
        QApplication::processEvents();
        const auto folder=qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
        if(!folder.isEmpty())window.grab().save(folder+"/"+title+".png");
    };
    list->setCurrentRow(0);
    off->click();
    window.setActiveProfileSectionsForTesting({list->item(2)->data(Qt::UserRole).toString()});
    require(list->currentRow()==0 && off->isChecked() && list->item(2)->data(Qt::UserRole+12).toBool(),
        "First live snapshot changed the profile while editing FilmFI Off");
    requireControl<QPushButton>(window,"config.motion.filmfi.on")->click();
    const QString status=QStringLiteral("FilmFI active \u00b7 59.94 fps \u2192 59.94 Hz \u00b7 Native 60 Ultra \u00b7 100% strength");
    window.setMotionPlaybackForTesting(status);
    const std::vector<DisplayOutputMode> epson={{3840,2160,{60000,1001}},{3840,2160,{60,1}},{3840,2160,{50,1}}};
    modes->setInventory(epson,{},false,QSize(3840,2160),true,"always","EPSON PJ");
    require(live && live->text().contains(status) && input->count()==8 && preview->isHidden() &&
        display->text().contains("EPSON PJ"),"Initial live/sample display is incorrect");
    input->setCurrentIndex(1);
    require(preview->text().contains("59.94 Hz") && preview->text().contains("FilmFI on"),
        ("Missing Epson Auto fallback: "+preview->text()).toStdString().c_str());
    auto dbl=epson;dbl.push_back({3840,2160,{48000,1001}});
    modes->setInventory(dbl,{},false,QSize(3840,2160),true,"always");
    require(preview->text().contains("47.952 Hz"),"Display change did not recalculate sample");
    modes->setInventory(epson,{},false,QSize(3840,2160),true,"always","EPSON PJ");
    here->click();
    require(list->currentRow()==1 && off->isChecked() && help->text().contains("cadence mismatch"),
        "Selected shortcut group or Auto setting was lost");
    cycles->click();
    require(list->currentRow()==2 && preview->text().contains("bypassed"),"Film-rate sample incorrectly activated sports");
    input->setCurrentIndex(6);
    require(preview->text().contains("Native 60 Ultra") && preview->text().contains("100%"),"Missing native sample");
    shot("Motion-Ultra");
    cycles->click();
    require(list->currentRow()==3 && off->isChecked() && help->text().contains("Both methods are off") &&
        preview->text().contains("Original frames") && live->text().contains(status) &&
        list->item(2)->data(Qt::UserRole+12).toBool(),"Off edit changed live status or activation");
    shot("Motion-Editing-Off");
    cycles->click();cycles->click();
    require(list->currentRow()==2 && readBytes(path)==original,"Cycle failed to wrap or wrote the profile");
    modes->setInventory({}, {}, false,{},false,"always");
    require(preview->text().contains("Unverified"),"Stale output survived disconnect");
    modes->setInventory(epson,{},false,QSize(3840,2160),true,"never");
    require(preview->text().contains("Current"),"Preview ignored Switch Never");
    window.setMotionPlaybackForTesting("FilmFI off \u00b7 Smooth Motion active");
    require(live->text().contains("FilmFI off") && live->text().contains("Smooth Motion active"),
        "Status hid the FilmFI switch when Smooth Motion was active");
    window.setMotionPlaybackForTesting({});
    require(live->text().contains("unavailable") && !preview->isHidden(),"Stale playback or missing preview");
    input->setCurrentIndex(0);
    require(preview->isHidden(),"Preview cannot be dismissed");
    display->click();
    require(pages->currentIndex()==22,"Motion did not open Display");
}

void testFilmFiAdvancedRefresh()
{
    QTemporaryDir directory;
    const QString path=copyFixture(directory);
    QFile file(path);
    require(file.open(QIODevice::Append),"Cannot add advanced fixture");
    file.write("\n[vprenderer.motion.Default]\nfilmfi: true\nfilmfi_refresh_rate: prefer_2x\n"
               "filmfi_preferred_24: 3840x2160p48\n"
               "[vprenderer.motion.Child]\nlabel: Child\nfilmfi_refresh_rate: advanced\n"
               "[output_display.Default]\nmode_policy: native\n");
    file.close();
    const auto original=readBytes(path);
    ConfigEditorWindow window(path,0,true);
    window.resize(1120,860);
    window.selectPage(24);window.show();QApplication::processEvents();
    auto* profiles=requireControl<QListWidget>(window,"config.vprenderer.motion.profiles");
    auto* editor=static_cast<FilmFiModeEditor*>(requireControl<QWidget>(window,"filmfi.modeEditor"));
    auto* primary=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi_preferred_24");
    auto* reset=requireControl<QPushButton>(window,"config.vprenderer.motion.filmfi_preferred_24.reset_override");
    auto* backup=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi_fallback_24");
    auto* output=requireControl<QLabel>(window,"filmfi.preview.24");
    auto* fractional=requireControl<QLabel>(window,"filmfi.preview.23976");
    const DisplayOutputMode fifty{3840,2160,{50,1}},sixty{3840,2160,{60,1}},doubleFilm{3840,2160,{48,1}};
    const std::vector<DisplayOutputMode> all{fifty,sixty,doubleFilm,{3840,2160,{60000,1001}},
        {3840,2160,{48000,1001}},{1920,1080,{48,1}},{3840,2160,{120,1}}};
    profiles->setCurrentRow(0);
    editor->setInventory(all,{},false,QSize(3840,2160),true,"always");
    require(!primary->isVisible() && output->text()=="48 Hz" && fractional->text()=="47.952 Hz",
        "Prefer 2x preview did not follow the source timing family");
    profiles->setCurrentRow(1);
    require(primary->isVisible() && primary->currentData()=="3840x2160p48" && !reset->isEnabled() &&
        primary->findData("1920x1080p48")<0 && primary->findData("3840x2160p120")<0,
        "FilmFI Advanced did not respect inherited resolution and rate constraints");
    require(readBytes(path)==original,"Mode discovery wrote settings");
    selectData(primary,"auto");
    require(!backup->isEnabled() && output->text()=="60 Hz","Auto row failed to clear inherited preference");
    reset->click();
    require(primary->currentData()=="3840x2160p48" && backup->isEnabled(),"Reset lost preferred mode");
    selectData(primary,"3840x2160p50");
    selectData(backup,"3840x2160p48");
    require(output->text()=="50 Hz" && primary->currentText()=="50 Hz" && backup->currentText()=="48 Hz" &&
        primary->toolTip()=="3840x2160p50","Advanced view must expose both timings and the full selected mode");
    editor->setInventory(all,{sixty,doubleFilm},true,{},true,"always");
    require(primary->currentText().contains("unavailable") && output->text()=="48 Hz (Fallback)",
        "Custom list failed to exclude a saved mode or show fallback");
    editor->setInventory({sixty},{},false,QSize(3840,2160),true,"always");
    require(backup->currentText().contains("unavailable") && output->text()=="60 Hz (Auto)",
        "Disconnect lost the backup preference or Auto path");
    editor->setInventory(all,{},false,QSize(3840,2160),true,"never");
    require(output->text()=="Current","Switch Never preview promised a mode switch");
    editor->setInventory(all,{},false,QSize(3840,2160),true,"always");
    auto* live=window.findChild<QStackedWidget*>("settingsPages")->currentWidget()->findChild<QLabel*>("pageDescription");
    require(live && live->text().contains("unavailable"),"Offline editor invented active playback");
    window.setMotionPlaybackForTesting("FilmFI active \u00b7 24 fps \u2192 50 Hz \u00b7 Film \u00b7 60% strength");
    require(live->text().contains("FilmFI active"),"Missing live banner");
    require(output->text()=="50 Hz" && backup->currentData()=="3840x2160p48","Reconnect lost saved modes");
    const auto images=qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if(!images.isEmpty()) {QApplication::processEvents();window.grab().save(images+"/filmfi-advanced.png");}
    profiles->setCurrentRow(0);
    require(live->text().contains("FilmFI active"),"Selecting an editor profile changed the runtime status");
    profiles->setCurrentRow(1);
    window.setMotionPlaybackForTesting("Smooth Motion fallback");
    require(live->text().contains("fallback"),"Fallback is missing from Motion");
    window.setMotionPlaybackForTesting({});
    require(live->text().contains("unavailable"),"Stale live status survived disconnect");
    save(window);
    ConfigEditorWindow reopened(path,0,true);
    reopened.selectPage(24);
    requireControl<QListWidget>(reopened,"config.vprenderer.motion.profiles")->setCurrentRow(1);
    require(requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi_preferred_24")->currentData()=="3840x2160p50" &&
        requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi_fallback_24")->currentData()=="3840x2160p48" &&
        !readBytes(path).contains("filmfi_preferred_25:") && !readBytes(path).contains("allowed_modes:"),
        "Save/reopen lost overrides or wrote unrelated defaults");
}

void testFilmFiAdvancedProcessing()
{
    QTemporaryDir directory;
    const QString path=directory.filePath("VideoProcessor.cfg");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly),"Cannot create Motion processing fixture");
    // A missing output profile or monitor triggers a separate migration at
    // startup. Begin clean so even a pending (unsaved) processing edit fails.
    file.write("[general]\nrenderer: VP Renderer\nswitch_refresh_rate: fullscreen_only\n"
               "[output_display.Default]\nmonitor: auto\nmode_policy: auto\nrestore_previous_mode: true\n"
               "[vprenderer.motion.BaseMotion]\nfilmfi: true\nfilmfi_sports: true\n"
               "filmfi_strength: 100\nfilmfi_sports_fps: 60\nfilmfi_sports_mode: native_five\n"
               "filmfi_camera: on\nfilmfi_analysis: 960\n"
               "[vprenderer.motion.Second]\nlabel: Second\nfilmfi_refresh_rate: 59.94\n"
               "# keep the second profile\n"
               "[vprenderer.motion.LegacyAdaptive]\nfilmfi_sports_fps: 30\nfilmfi_sports_mode: adaptive\nfilmfi_analysis: 480\n"
               "[vprenderer.motion.LegacyNative]\nfilmfi_sports_fps: 60\nfilmfi_sports_mode: standard\nfilmfi_graphics: high\n");
    file.close();
    const auto original=readBytes(path);
    ConfigEditorWindow window(path,0,true);
    window.resize(1240,1250);
    window.selectPage(21);window.show();QApplication::processEvents();
    const auto control=[](ConfigEditorWindow& editor,const QString& key) {
        return requireControl<QComboBox>(editor,"config.vprenderer.motion.filmfi_"+key);
    };
    const auto field=[&](const QString& key) {return control(window,key);};
    // selectData can add an unknown value. A manual choice must actually be
    // offered to someone using the editor, with its dependencies satisfied.
    const auto choose=[](QComboBox* box,const QString& value) {
        const int index=box->findData(value);
        require(box->isVisible() && box->isEnabled() && index>=0 &&
            box->model()->flags(box->model()->index(index,0)).testFlag(Qt::ItemIsEnabled),
            ("Unavailable FilmFI choice "+box->objectName()+" = "+value).toStdString().c_str());
        selectData(box,value);
    };
    const auto processing=[](ConfigEditorWindow& editor,const QString& key) {
        return requireControl<QPushButton>(editor,"config.motion.processing."+key);
    };
    const auto checkAdvanced=[&](ConfigEditorWindow& editor) {
        require(processing(editor,"advanced")->isVisible() && processing(editor,"advanced")->isChecked() &&
            !processing(editor,"preset")->isChecked() &&
            !control(editor,"sports")->isVisible() &&
            !requireControl<QPushButton>(editor,"config.vprenderer.motion.filmfi_sports.reset_override")->isVisible(),
            "The preset picker or its reset is still visible in Advanced");
        for(const char* key:{"cadence","midpoint","samples","camera","limit","analysis","retry",
                              "pan_limit","spacing","sensitivity","ghost","graphics"}) {
            auto* box=control(editor,key);
            require(box->isVisible() && !box->currentData().toString().isEmpty() &&
                box->findData("preset")==-1,
                ("Advanced needs a visible, concrete value for "+box->objectName()).toStdString().c_str());
        }
    };
    auto* list=requireControl<QListWidget>(window,"config.vprenderer.motion.profiles");
    auto* reset=requireControl<QPushButton>(window,"config.motion.processingReset");
    auto* preview=requireControl<QLabel>(window,"config.motion.processingPreview");
    auto* preset=field("sports");
    auto* cadence=field("cadence");
    auto* midpoint=field("midpoint");
    const auto images=qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    const auto shot=[&](const QString& suffix) {
        if(images.isEmpty())return;
        QApplication::processEvents();
        require(window.grab().save(images+"/filmfi-"+suffix+".png"),"Cannot save FilmFI review image");
    };

    // Partial overrides predate the editor switch. Show them without
    // materializing missing controls, dirtying the file or inheriting them.
    list->setCurrentRow(0);
    checkAdvanced(window);
    require(cadence->currentData()=="60" && field("camera")->currentData()=="on" &&
        field("analysis")->currentData()=="960" && field("samples")->currentData()=="5" &&
        field("sensitivity")->isEnabled(),"Legacy processing choices were not resolved");
    list->setCurrentRow(2);
    require(cadence->currentData()=="30" && field("analysis")->currentData()=="adaptive",
        "Dormant legacy width replaced adaptive analysis");
    list->setCurrentRow(3);
    require(cadence->currentData()=="60" && field("graphics")->currentData()=="off",
        "Unrelated legacy graphics setting activated a new guard");
    list->setCurrentRow(1);
    require(processing(window,"preset")->isVisible() && processing(window,"preset")->isChecked() &&
        processing(window,"advanced")->isVisible() && !processing(window,"advanced")->isChecked() &&
        preset->isVisible() && preset->currentData()=="native_five" &&
        field("strength")->currentData()=="100" && !cadence->isVisible() && !reset->isVisible(),
        "A child profile inherited its parent's manual processing");
    require(readBytes(path)==original && !hasPendingConfigurationChanges(window),
        "Reading legacy overrides or switching Motion profiles changed the document");
    shot("preset");

    processing(window,"advanced")->click();
    checkAdvanced(window);
    require(cadence->currentData()=="60" && field("camera")->currentData()=="off" &&
        field("analysis")->currentData()=="720" && field("samples")->currentData()=="5" &&
        field("limit")->currentData()=="50" && !field("sensitivity")->isEnabled() &&
        !midpoint->isEnabled() && !field("retry")->isEnabled() && preview->text().contains("12.5%"),
        "Advanced did not start with the inherited Five-Sample preset's actual values");
    for(size_t i=0;i<MotionConfig::ControlCount;++i) {
        auto* choice=requireControl<QComboBox>(window,
            "config.vprenderer.motion."+QString::fromLatin1(MotionConfig::AdvancedKeys[i]));
        for(const char* key:MotionConfig::AdvancedChoices[i])
            if(key)require(choice->findData(key)>=0,"Missing direct processing choice");
    }
    choose(field("samples"),"3");
    choose(field("graphics"),"off");
    choose(field("samples"),"5");
    require(field("graphics")->currentData()!="off","Five samples left required graphic protection off");
    choose(field("samples"),"3");
    choose(field("graphics"),"off");
    choose(field("camera"),"on");
    require(field("graphics")->currentData()!="off","Camera weighting left required graphic protection off");
    choose(field("samples"),"5");
    window.setActiveProfileSectionsForTesting({list->item(0)->data(Qt::UserRole).toString()});
    require(list->currentRow()==1 && field("sensitivity")->isEnabled() &&
        preview->text().contains("12.5%") && preview->text().contains("50%"),
        "Camera weighting changed the ceiling or live status interrupted an edit");
    choose(field("sensitivity"),"200");
    choose(field("ghost"),"high");
    choose(field("graphics"),"low");
    choose(field("limit"),"65");
    require(preview->text().contains("16.25%") && preview->text().contains("35%"),
        "Native five-sample preview lost the 65% ceiling");
    choose(field("samples"),"3");
    shot("direct-only");
    choose(field("strength"),"60");
    require(preview->text().contains("19.5%") && preview->text().contains("61%"),
        "Three-sample preview does not reflect Strength");
    shot("processing");

    choose(cadence,"30");
    choose(midpoint,"pan");
    checkAdvanced(window);
    require(!field("samples")->isEnabled() && !field("spacing")->isEnabled(),
        "30 fps pan correction enabled unrelated sample controls");
    choose(field("pan_limit"),"10");
    choose(midpoint,"subframe");
    require(!field("pan_limit")->isEnabled(),"Exposure still enables pan correction");
    choose(field("spacing"),"16");
    choose(midpoint,"single");
    choose(field("analysis"),"adaptive");
    choose(field("retry"),"off");
    require(!field("spacing")->isEnabled(),"Adaptive 30 fps left exposure spacing active");
    choose(cadence,"20");
    require(!midpoint->isEnabled() && !field("retry")->isEnabled(),"20 fps exposed unsupported controls");
    choose(cadence,"film");
    choose(field("analysis"),"adaptive");
    checkAdvanced(window);
    require(!midpoint->isEnabled() && !field("samples")->isEnabled() &&
        field("retry")->isEnabled() && preview->text().contains("30%"),
        "Film analysis or strength preview is incorrect");
    auto* inputs=requireControl<QComboBox>(window,"config.motion.previewInput");
    auto* verdict=requireControl<QLabel>(window,"config.motion.previewResult");
    auto* display=static_cast<FilmFiModeEditor*>(requireControl<QWidget>(window,"filmfi.modeEditor"));
    display->setInventory({{3840,2160,{60000,1001}},{3840,2160,{60,1}}},{},false,QSize(3840,2160),true,"always");
    inputs->setCurrentIndex(1); // 23.976 fps
    require(verdict->text().contains("FilmFI on") && !verdict->text().contains("Native 60"),
        "Film input preview still follows the hidden Native 60 preset");
    shot("processing-film");
    choose(field("analysis"),"480");
    choose(cadence,"60");
    require(verdict->text().contains("bypassed"),"Changing manual cadence left the old film eligibility visible");
    inputs->setCurrentIndex(6); // 59.94 fps
    require(verdict->text().contains("FilmFI on") && !verdict->text().contains("Five-Sample"),
        "Three-sample input preview still describes the dormant five-sample preset");
    inputs->setCurrentIndex(0);
    require(!field("retry")->isEnabled() && field("camera")->currentData()=="on" &&
        field("samples")->currentData()=="3","Changing cadence lost the manual sample settings");
    requireControl<QPushButton>(window,"config.motion.filmfi.off")->click();
    require(!cadence->isVisible() && !reset->isVisible(),"FilmFI Off left processing controls visible");
    requireControl<QPushButton>(window,"config.motion.filmfi.on")->click();
    checkAdvanced(window);
    save(window);
    const auto saved=readBytes(path);
    const auto start=saved.indexOf("[vprenderer.motion.Second]");
    const auto end=saved.indexOf("[vprenderer.motion.LegacyAdaptive]",start);
    require(start>=0 && end>start,"Missing second Motion profile");
    const auto second=saved.mid(start,end-start);
    for(const char* entry:{"filmfi_processing: advanced","filmfi_cadence: 60","filmfi_midpoint: single",
                          "filmfi_samples: 3","filmfi_limit: 65","filmfi_camera: on","filmfi_sensitivity: 200",
                          "filmfi_ghost: high","filmfi_graphics: low","filmfi_pan_limit: 10",
                          "filmfi_spacing: 16","filmfi_analysis: 480","filmfi_retry: off"})
        require(second.contains(entry),(std::string("Missing explicit FilmFI choice ")+entry).c_str());
    require(!second.contains("filmfi_sports") && saved.left(start)==original.left(original.indexOf("[vprenderer.motion.Second]")),
        "An Advanced edit rewrote the parent profile or the inherited preset");

    processing(window,"preset")->click();
    require(preset->isVisible() && preset->currentData()=="native_five" && !cadence->isVisible(),
        "Returning to Preset lost the inherited mode");
    choose(preset,"pan");
    save(window);
    require(readBytes(path).contains("filmfi_processing: preset") &&
        readBytes(path).contains("filmfi_analysis: 480"),"Preset discarded the saved manual settings");
    window.hide();
    ConfigEditorWindow reopened(path,0,true);
    reopened.selectPage(21);reopened.show();QApplication::processEvents();
    auto* again=requireControl<QListWidget>(reopened,"config.vprenderer.motion.profiles");
    again->setCurrentRow(1);
    require(processing(reopened,"preset")->isChecked() && control(reopened,"sports")->currentData()=="pan" &&
        !hasPendingConfigurationChanges(reopened),"Reopening dormant controls enabled manual processing");
    processing(reopened,"advanced")->click();
    checkAdvanced(reopened);
    require(control(reopened,"cadence")->currentData()=="60" &&
        control(reopened,"camera")->currentData()=="on" && control(reopened,"analysis")->currentData()=="480" &&
        requireControl<QLabel>(reopened,"config.motion.processingPreview")->text().contains("19.5%"),
        "Switching back to Advanced loaded the new preset instead of the saved direct controls");
    again->setCurrentRow(0);
    require(control(reopened,"analysis")->currentData()=="960","Manual width leaked to another profile");
    again->setCurrentRow(1);
    require(control(reopened,"analysis")->currentData()=="480","Profile switch discarded pending edits");
    requireControl<QPushButton>(reopened,"config.motion.processingReset")->click();
    checkAdvanced(reopened);
    require(control(reopened,"cadence")->currentData()=="30" && control(reopened,"midpoint")->currentData()=="pan" &&
        control(reopened,"analysis")->currentData()=="720" && control(reopened,"pan_limit")->currentData()=="15",
        "Advanced reset did not load the selected preset's processing values");
    save(reopened);
    const auto finalText=readBytes(path);
    require(finalText.contains("# keep the second profile") && finalText.contains("filmfi_strength: 60") &&
        finalText.contains("filmfi_refresh_rate: 59.94") && finalText.contains("filmfi_analysis: 960") &&
        finalText.contains("filmfi_camera: on"),"Reset disturbed the first profile, Strength or refresh preferences");
}

void testFilmFiMotionProfileSettings()
{
    std::string expected;
    require(!RendererProfileConfig::ValidateProfileSetting("motion","filmfi","maybe",expected),
        "FilmFI accepted a non-boolean switch");
    for(const char* rate:{"best","prefer_2x","advanced","59.94","60"})
        require(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_refresh_rate",rate,expected),
            "FilmFI rejected a supported refresh policy");
    for(const char* bad:{"","auto","50","59.95","60Hz"})
        require(!RendererProfileConfig::ValidateProfileSetting("motion","filmfi_refresh_rate",bad,expected),
            "FilmFI accepted an unsupported refresh policy");
    for(int n=5;n<=100;n+=5)
        require(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_strength",std::to_string(n),expected),
            "FilmFI rejected an allowed strength");
    for(const char* bad:{"","0","-5","1","6","95%","100.0","105","999999999999999999999"})
        require(!RendererProfileConfig::ValidateProfileSetting("motion","filmfi_strength",bad,expected),
            "FilmFI accepted invalid strength");

    QTemporaryDir directory;
    const QString path=copyFixture(directory);
    QFile file(path);
    require(file.open(QIODevice::Append),"Cannot add FilmFI fixture");
    file.write("\n[vprenderer.motion.Default]\nsmooth_motion: auto\nframe_mixer: linear\nfilmfi: yes\nfilmfi_strength: 75\n"
               "filmfi_refresh_rate: 59.94\n"
               "[vprenderer.motion.Child]\nlabel: Child\nsmooth_motion: off\nframe_mixer: oversample\n"
               "[output_display.Default]\nmode_policy: advanced\nallowed_modes: 1920x1080p50\n");
    file.close();
    const auto original=readBytes(path);
    ConfigEditorWindow window(path,0,true);
    window.selectPage(21);window.show();QApplication::processEvents();
    auto* profiles=requireControl<QListWidget>(window,"config.vprenderer.motion.profiles");
    auto* filmOn=requireControl<QPushButton>(window,"config.motion.filmfi.on");
    auto* filmOff=requireControl<QPushButton>(window,"config.motion.filmfi.off");
    auto* enabled=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi");
    auto* sports=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi_sports");
    auto* resetSports=requireControl<QPushButton>(window,"config.vprenderer.motion.filmfi_sports.reset_override");
    auto* strength=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi_strength");
    auto* reset=requireControl<QPushButton>(window,"config.vprenderer.motion.filmfi.reset_override");
    auto* resetStrength=requireControl<QPushButton>(window,"config.vprenderer.motion.filmfi_strength.reset_override");
    auto* rate=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi_refresh_rate");
    auto* resetRate=requireControl<QPushButton>(window,"config.vprenderer.motion.filmfi_refresh_rate.reset_override");
    require(!enabled->isVisible() && strength->isVisible() && rate->isVisible(),"Motion should own FilmFI controls");
    profiles->setCurrentRow(1);
    window.selectPage(24);QApplication::processEvents();
    require(filmOn->isVisible() && filmOn->isChecked() && profiles->currentRow()==1 &&
        !enabled->isVisible() && strength->isVisible(),"FilmFI did not follow the selected Motion profile");
    requireControl<QToolButton>(window,"rendererSection.motionHelp")->setChecked(true);
    QStringList visibleHelp;
    auto* page=requireControl<QStackedWidget>(window,"settingsPages")->currentWidget();
    for(auto* label:page->findChildren<QLabel*>())
        if(label->isVisible() && label->property("help").toBool())visibleHelp.append(label->text());
    const QString help=visibleHelp.join(u'\n');
    require(help.contains("59.94 Hz for 23.976 or 29.97 fps") && help.contains("60 Hz for 24 or 30 fps") &&
        help.contains("50 Hz for 25 fps") && help.contains("48 Hz"),
        "FilmFI does not explain preferred and alternate output rates");
    require(help.contains("Switch refresh rate") && help.contains("Never") && help.contains("custom mode list") &&
        help.contains("every input") && help.contains("unavailable") && rate->toolTip().contains("higher refresh rate"),
        "FilmFI does not explain automatic and fixed rates or Display limits");
    require(!reset->isEnabled() && !resetStrength->isEnabled() && !resetRate->isEnabled(),
        "Inherited FilmFI values appear overridden");
    require(rate->isVisible() && rate->isEnabled() && rate->currentData()=="59.94" && rate->count()==5 &&
        rate->itemText(rate->findData("best"))=="Auto (default)" &&
        rate->itemText(rate->findData("59.94"))=="Fixed 59.94 Hz" &&
        rate->itemText(rate->findData("60"))=="Fixed 60 Hz","Invalid FilmFI refresh menu or inherited rate");
    require(enabled->isEnabled() && enabled->currentData()=="true" &&
        strength->isEnabled() && strength->currentData()=="75","FilmFI inheritance failed");
    require(strength->count()==20 && strength->findData("5")>=0 && strength->findData("100")>=0 &&
        strength->findData("76")<0,"Invalid FilmFI strength menu");
    require(sports->isVisible() && sports->isEnabled() && !resetSports->isEnabled() &&
        sports->currentData()=="false" && sports->currentText()=="Film (default)" &&
        sports->accessibleDescription().contains("59.94p") && sports->accessibleDescription().contains("matching output"),
        "Existing FilmFI profiles must default to Film and explain Sports eligibility");
    require(readBytes(path)==original,"Loading FilmFI fields rewrote a motion profile");
    require(sports->count()==11 && sports->findData("60")>=0 && sports->findData("20")>=0 && sports->findData("30")>=0,
        "The FilmFI selector must offer Film and both Sports modes");
    for(const char* effect:{"subframe","pan","adaptive"}) {
        selectData(sports,effect);
        require(sports->currentData()==effect && strength->isEnabled() &&
            strength->currentData()=="75" && resetSports->isEnabled(),"Sports 30 effect lost its strength or override");
    }
    selectData(sports,"30");
    require(sports->currentText().contains("Sports 30") && resetSports->isEnabled() &&
        strength->currentData()=="75" && strength->accessibleDescription().contains("generated midpoint") &&
        rate->isEnabled() && rate->currentData()=="59.94","Sports changed inherited settings or lost its strength guidance");
    resetSports->click();
    require(!resetSports->isEnabled() && sports->currentData()=="false" &&
        strength->accessibleDescription().contains("film cadence"),"Sports reset lost Film defaults");
    auto* refresh=requireControl<QComboBox>(window,"config.general.switch_refresh_rate");
    selectData(refresh,"never");
    filmOff->click();
    require(!sports->isEnabled() && !strength->isEnabled() && !rate->isEnabled() && rate->currentData()=="59.94",
        "Disabled FilmFI changed the saved rate or left controls enabled");
    require(reset->isEnabled() && reset->isVisible(),"FilmFI override cannot be reset");
    reset->click();
    auto* fallback=requireControl<QComboBox>(window,"config.vprenderer.motion.smooth_motion");
    require(fallback->currentData()=="off" && fallback->accessibleName()=="Fallback" && filmOn->isChecked(),
        "FilmFI reset changed the independent fallback");
    require(enabled->currentData()=="true" && strength->isEnabled() && rate->isEnabled(),
        "Reset lost inherited FilmFI mode");
    selectData(rate,"best");
    require(resetRate->isEnabled() && strength->currentData()=="75" && !resetStrength->isEnabled(),
        "Changing the refresh rate changed strength or lost its override");
    resetRate->click();
    require(rate->currentData()=="59.94" && !resetRate->isEnabled(),"Refresh reset lost inheritance");
    selectData(rate,"60");
    selectData(sports,"20");
    require(sports->currentText().contains("Sports 20") &&
        strength->accessibleDescription().contains("two of every three"),"Sports 20 timing is not explained");
    selectData(strength,"35");
    profiles->setCurrentRow(0);QApplication::processEvents();
    require(profiles->currentRow()==0 && sports->currentData()=="false" && strength->currentData()=="75" && reset->isEnabled() &&
        rate->currentData()=="59.94" && resetRate->isEnabled(),
        "FilmFI selected the wrong Motion profile or changed its parent");
    profiles->setCurrentRow(1);QApplication::processEvents();
    require(profiles->currentRow()==1 && sports->currentData()=="20" && strength->currentData()=="35" &&
        rate->currentData()=="60" && resetRate->isEnabled() && !reset->isEnabled() && resetStrength->isEnabled(),
        "Revisiting the child lost its FilmFI override");
    resetStrength->click();
    require(strength->currentData()=="75" && !resetStrength->isEnabled(),"Strength reset lost inheritance");
    filmOff->click();
    filmOn->click();
    require(strength->isEnabled() && rate->isEnabled() && rate->currentData()=="60",
        "Toggling FilmFI lost its fixed rate or required Smooth Motion");
    require(refresh->currentData()=="never","Enabling FilmFI overrode the display switching policy");
    selectData(strength,"35");
    save(window);
    ConfigFile config;
    require(config.Load(path.toStdString()),"Could not reload FilmFI profiles");
    std::string policy, allowed;
    require(config.TryGetString("output_display.default","mode_policy",policy) && policy=="advanced" &&
        config.TryGetString("output_display.default","allowed_modes",allowed) && allowed=="1920x1080p50",
        "Saving a fixed FilmFI rate changed the custom display mode list");
    MotionConfig::Settings motion;
    auto switched=motion;
    switched.filmFi=true;
    require(switched.Fingerprint()!=motion.Fingerprint(),"FilmFI switch leaves stale motion history");
    MotionConfig::Read(config,"vprenderer.motion.default",motion);
    require(motion.filmFi && !motion.filmFiSports && motion.filmFiStrength==75 && motion.filmFiRefreshRate=="59.94" && motion.smoothMotion=="auto" &&
        motion.mixer=="linear","Editing FilmFI altered the default Motion profile");
    require(MotionConfig::Mix(motion,24,60) && !MotionConfig::Mix(motion,24,48),
        "FilmFI changed the Auto frame mixing decision");
    MotionConfig::Read(config,"vprenderer.motion.child",motion);
    require(motion.filmFi && motion.filmFiSports && motion.filmFiSportsFps==20 && motion.filmFiStrength==35 && motion.filmFiRefreshRate=="60" && motion.smoothMotion=="off" &&
        motion.mixer=="oversample" && !MotionConfig::Mix(motion,24,60),
        "Saving FilmFI modified the child's Smooth Motion mode or filter");
    auto changedStrength=motion;
    changedStrength.filmFiStrength=75;
    require(changedStrength.Fingerprint()!=motion.Fingerprint(),"FilmFI strength is missing from profile identity");

    ConfigEditorWindow reopened(path,0,true);
    reopened.selectPage(24);
    requireControl<QListWidget>(reopened,"config.vprenderer.motion.profiles")->setCurrentRow(1);
    auto* savedMode=requireControl<QComboBox>(reopened,"config.vprenderer.motion.smooth_motion");
    auto* savedMixer=requireControl<QComboBox>(reopened,"config.vprenderer.motion.frame_mixer");
    require(requireControl<QComboBox>(reopened,"config.general.switch_refresh_rate")->currentData()=="never",
        "Saving FilmFI changed the display switching policy");
    auto* savedFilmFi=requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi");
    auto* savedStrength=requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi_strength");
    auto* savedRate=requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi_refresh_rate");
    require(savedMode->currentData()=="off" && savedMixer->currentData()=="oversample" &&
        savedRate->isEnabled() && savedRate->currentData()=="60" &&
        savedFilmFi->isEnabled() && savedFilmFi->currentData()=="true" &&
        requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi_sports")->currentData()=="20" &&
        savedStrength->isEnabled() && savedStrength->currentData()=="35",
        "Independent FilmFI settings were lost on reopen");
    auto* restored=requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi_sports");
    for(const char* mode:{"subframe","adaptive","pan"}) {
        selectData(restored,mode);
        save(reopened);
        require(readBytes(path).contains(QByteArray("filmfi_sports_mode: ")+mode) &&
            readBytes(path).contains("filmfi_sports_fps: 30"),"Sports 30 choice lost on save");
    }
    selectData(savedStrength,"100");
    for(const char* mode:{"native_ultra","native_five","native_adaptive","native_five_adaptive"}) {
        selectData(restored,mode);
        save(reopened);
        require(readBytes(path).contains(QByteArray("filmfi_sports_mode: ")+mode) &&
            readBytes(path).contains("filmfi_sports_fps: 60") &&
            savedStrength->accessibleDescription().contains(QString::fromLatin1(mode)=="native_five"?"50%":"35%"),
            "Native variant selection or strength is wrong");
        auto* profile=requireControl<QListWidget>(reopened,"config.vprenderer.motion.profiles");
        profile->setCurrentRow(0);profile->setCurrentRow(1);
        require(restored->currentData().toString()==QString::fromLatin1(mode),"Native variant lost on reload");
    }
    selectData(restored,"60");
    selectData(savedStrength,"60");
    save(reopened);
    require(readBytes(path).contains("filmfi_sports_fps: 60") &&
        readBytes(path).contains("filmfi_sports_mode: standard") &&
        savedStrength->accessibleDescription().contains("70%") &&
        savedStrength->accessibleDescription().contains("15%"),"Native 60 lost its cadence or exposure weights");
    selectData(restored,"30");
    save(reopened);
    require(readBytes(path).contains("filmfi_sports: true") && readBytes(path).contains("filmfi_sports_fps: 30"),
        "Switching back to Sports 30 lost the boolean or rate");
    requireControl<QPushButton>(reopened,"config.vprenderer.motion.filmfi_sports.reset_override")->click();
    save(reopened);
    require(!readBytes(path).contains("filmfi_sports:") && !readBytes(path).contains("filmfi_sports_fps:") &&
        !readBytes(path).contains("filmfi_sports_mode:"),"Reset must remove all Sports overrides");
}

void testMotionAndChromaControlsPersistAndExposeNewTab()
{
    QTemporaryDir directory;
    const QString path=copyFixture(directory);
    QFile file(path); require(file.open(QIODevice::Append),"Cannot add Motion fixture");
    file.write("\n[vprenderer.scaling.Default]\nchroma_upscaler: bicubic\n[vprenderer.motion]\nsmooth_motion: off\nframe_mixer: oversample\ndeinterlace: auto\ndeinterlace_algorithm: bwdif\nfield_order: auto\ndeinterlace_cadence: field\ndeinterlace_skip_spatial: false\n");file.close();
    ConfigEditorWindow window(path,0,true);window.selectPage(21);window.show();QApplication::processEvents();
    auto* tabs=requireControl<QTabBar>(window,"settingsSectionTabs");
    require(tabs->count()==8 && tabs->tabText(6)=="Motion" && tabs->currentIndex()==6 &&
        tabs->tabData(7).toInt()==11,"Motion should replace the separate FilmFI tab");
    auto* mode=requireControl<QComboBox>(window,"config.vprenderer.motion.smooth_motion");
    auto* mixer=requireControl<QComboBox>(window,"config.vprenderer.motion.frame_mixer");
    require(mode->currentData()=="off"&&mixer->currentData()=="oversample","Motion defaults changed");
    auto* filmFi=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi");
    auto* strength=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi_strength");
    auto* rate=requireControl<QComboBox>(window,"config.vprenderer.motion.filmfi_refresh_rate");
    require(filmFi->isEnabled() && filmFi->currentData()=="false" &&
        !rate->isEnabled() && rate->currentData()=="best" &&
        !strength->isEnabled() && strength->currentData()=="60","Legacy profile changed FilmFI defaults");
    auto* filmOn=requireControl<QPushButton>(window,"config.motion.filmfi.on");
    auto* filmOff=requireControl<QPushButton>(window,"config.motion.filmfi.off");
    require(filmOff->isVisible() && filmOff->isChecked() && mode->isVisible() &&
        !strength->isVisible(),"Off must collapse unused controls");
    auto* advanced=requireControl<QToolButton>(window,"rendererSection.deinterlacing");
    require(!advanced->isChecked(),"Advanced deinterlacing should start collapsed");
    advanced->setChecked(true);
    for(const char* key:{"smooth_motion","frame_mixer","deinterlace","deinterlace_algorithm","field_order","deinterlace_cadence","deinterlace_skip_spatial"}) {
        auto* control=requireControl<QComboBox>(window,QString("config.vprenderer.motion.")+key);
        require(!control->toolTip().trimmed().isEmpty(),"Motion control tooltip is blank");
    }
    require(mixer->toolTip().contains("Applies only to smooth motion"),"Mixer relationship is not explained");

    window.selectPage(24);QApplication::processEvents();
    require(tabs->currentIndex()==6 && !filmFi->isVisible() && filmOn->isEnabled(),
        "FilmFI is unavailable with Smooth Motion off");
    filmOn->click();
    require(strength->isEnabled() && mode->currentData()=="off" && mixer->currentData()=="oversample",
        "Turning on FilmFI altered a legacy Motion profile");
    for(int width:{1040,1280}) {
        window.resize(width,700);
        QApplication::processEvents();
        require(rate->isEnabled() && !rate->visibleRegion().isEmpty() &&
            rate->fontMetrics().horizontalAdvance(rate->currentText())+24<=rate->width(),
            "The FilmFI refresh rate is clipped");
    }
    filmOff->click();
    require(!strength->isEnabled() && mode->currentData()=="off" && mixer->currentData()=="oversample",
        "Turning off FilmFI changed Smooth Motion or left strength enabled");
    window.selectPage(21);
    selectData(mode,"auto");
    require(mode->isVisible() && mode->currentData()=="auto" && !strength->isVisible(),
        "Smooth Motion should start in Auto when previously off");
    selectData(mode,"always");selectData(mixer,"mitchell_clamp");
    window.selectPage(24);QApplication::processEvents();
    require(filmFi->isEnabled() && !strength->isEnabled(),"FilmFI depends on the mixing filter");
    filmOn->click();
    require(strength->isEnabled(),"A non-linear mixer blocked FilmFI strength");
    selectData(strength,"85");
    require(mode->currentData()=="always" && mixer->currentData()=="mitchell_clamp",
        "FilmFI overwrote an existing Smooth Motion selection");
    window.selectPage(21);
    selectData(requireControl<QComboBox>(window,"config.vprenderer.motion.field_order"),"bottom");
    selectData(requireControl<QComboBox>(window,"config.vprenderer.motion.deinterlace_algorithm"),"yadif");
    selectData(requireControl<QComboBox>(window,"config.vprenderer.motion.deinterlace_cadence"),"frame");
    selectData(requireControl<QComboBox>(window,"config.vprenderer.motion.deinterlace_skip_spatial"),"true");
    window.selectPage(17);
    auto* chroma=requireControl<QComboBox>(window,"config.vprenderer.scaling.chroma_upscaler");
    require(chroma->findData("auto")==-1,"Chroma unexpectedly exposes Auto");
    selectData(chroma,"lanczos");save(window);
    ConfigEditorWindow reopened(path,0,true);reopened.selectPage(21);
    require(requireControl<QComboBox>(reopened,"config.vprenderer.motion.smooth_motion")->currentData()=="always","Smooth motion did not persist");
    require(requireControl<QComboBox>(reopened,"config.vprenderer.motion.frame_mixer")->currentData()=="mitchell_clamp","Mixer did not persist");
    reopened.selectPage(24);
    require(requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi")->currentData()=="true" &&
        requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi_strength")->currentData()=="85" &&
        requireControl<QComboBox>(reopened,"config.vprenderer.motion.filmfi_refresh_rate")->currentData()=="best" &&
        !readBytes(path).contains("filmfi_refresh_rate:") && !readBytes(path).contains("filmfi_sports:") &&
        !readBytes(path).contains("filmfi_sports_fps:"),
        "FilmFI settings did not persist or wrote a new refresh override");
    reopened.selectPage(17);require(requireControl<QComboBox>(reopened,"config.vprenderer.scaling.chroma_upscaler")->currentData()=="lanczos","Chroma did not persist");
    const QString images=qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES");
    if(!images.isEmpty()){reopened.resize(1040,700);reopened.show();reopened.selectPage(21);QApplication::processEvents();reopened.grab().save(images+"/motion.png");reopened.selectPage(24);QApplication::processEvents();reopened.grab().save(images+"/filmfi.png");reopened.selectPage(17);QApplication::processEvents();reopened.grab().save(images+"/chroma.png");}
}

void testExplicitPresetDefaultsAndOutputMatching()
{
    QTemporaryDir directory;
    const QString path=directory.filePath("VideoProcessor.cfg");
    ConfigEditorWindow window(path,0,true);
    QCoreApplication::processEvents();
    for (const char* key : { "upscaler", "downscaler", "sigmoid", "deband_strength", "dithering" })
        require(requireControl<QComboBox>(window,QString("config.vprenderer.scaling.")+key)->currentData().toString().compare("AUTO",Qt::CaseInsensitive)!=0,
            "Fresh defaults must resolve to explicit algorithms");
    require(requireControl<QComboBox>(window,"config.vprenderer.scaling.upscaler")->currentData()=="ewa_lanczossharp","High default scaler was not explicit");
    auto* depth=requireControl<QComboBox>(window,"config.vprenderer.scaling.display_bit_depth");
    require(depth->currentData()=="output" && depth->currentText()=="Match output format","New dither-depth policy is not explicit");
    require(requireControl<QComboBox>(window,"config.vprenderer.peak_detection")->currentData()=="high_quality","Peak default was not explicit");
    save(window);
    ConfigFile saved; require(saved.Load(path.toStdString(),ConfigFile::ReadPolicy::Fresh),"Cannot reload explicit defaults");
    std::string value;
    require(saved.TryGetString("vprenderer.scaling.default","dithering",value) && value=="blue_noise","Fresh dithering default did not persist");
    require(saved.TryGetString("vprenderer.scaling.default","display_bit_depth",value) && value=="output","Output matching did not persist");
}

void testExplicitAutoMigrationPreservesPerProfileChoices()
{
    QTemporaryDir directory; const QString path=directory.filePath("VideoProcessor.cfg");
    QFile file(path); require(file.open(QIODevice::WriteOnly),"Cannot create migration fixture");
    const QByteArray original="[vprenderer.Default]\ndithering: off # retain deliberate choice\ndisplay_bit_depth: 8\n[vprenderer.Hdr]\nshortcut: Ctrl+2\ndithering: AUTO\ndisplay_bit_depth: AUTO\n";
    file.write(original);file.close();
    ConfigEditorWindow window(path,0,true);QCoreApplication::processEvents();
    require(readBytes(path)==original,"Opening Config wrote the original file");
    save(window);
    ConfigFile saved;require(saved.Load(path.toStdString(),ConfigFile::ReadPolicy::Fresh),"Cannot reload migrated defaults");
    std::string value;
    require(saved.TryGetString("vprenderer.scaling.default","dithering",value) && value=="off","Explicit default Off was lost");
    require(saved.TryGetString("vprenderer.scaling.hdr","dithering",value) && value=="blue_noise","HDR Auto inherited Off");
    require(saved.TryGetString("vprenderer.scaling.hdr","display_bit_depth",value) && value=="output","HDR Auto inherited 8-bit");
    const auto bytes=readBytes(path);
    ConfigEditorWindow reopened(path,0,true);QCoreApplication::processEvents();
    require(readBytes(path)==bytes,"Reopening Config wrote another migration");
}

void testPresetResolutionPrecedesEditorSectionMigration()
{
    QTemporaryDir directory;const QString path=directory.filePath("VideoProcessor.cfg");
    QFile file(path);require(file.open(QIODevice::WriteOnly),"Cannot create preset fixture");
    file.write("[vprenderer.Default]\nquality: balanced\n[vprenderer.Fast]\nquality: fast\nshortcut: Ctrl+2\nupscaler: AUTO\ncontrast_recovery: AUTO\n");file.close();
    ConfigEditorWindow window(path,0,true);QCoreApplication::processEvents();save(window);
    ConfigFile saved;require(saved.Load(path.toStdString(),ConfigFile::ReadPolicy::Fresh),"Cannot reload preset fixture");
    std::string value;
    require(saved.TryGetString("vprenderer.fast","quality",value) && value=="fast","Legacy Fast fallback was lost");
    require(saved.TryGetString("vprenderer.scaling.fast","upscaler",value) && value=="none","Explicit Auto reset changed owner or precedence");
    require(saved.TryGetString("vprenderer.default","quality",value) && value=="balanced","Legacy Balanced fallback drifted");
    require(saved.HasSection("vprenderer.scaling.fast"),"Legacy Fast processing was not loaded into Scaling");
}

void testRenderingProcessingOwnershipSaveReopenAndRename()
{
    QTemporaryDir directory;const QString path=directory.filePath("VideoProcessor.cfg");
    QFile file(path);require(file.open(QIODevice::WriteOnly),"Cannot create processing fixture");
    const QByteArray original="# keep owner comment\n[general]\nrenderer: VP Renderer\n"
        "[vprenderer.Default]\ndithering: off # keep deliberate choice\ndisplay_bit_depth: 8\n"
        "[vprenderer.HDR]\nshortcut: Ctrl+2\ndithering: blue_noise\ndisplay_bit_depth: 10\n"
        "[vprenderer.scaling.Default]\nupscaler: bilinear\n"
        "[calibration_archive.operator_extension]\nkeep_this: exact # custom comment\n";
    file.write(original);file.close();ConfigEditorWindow window(path,0,true);
    require(readBytes(path)==original,"Opening Config wrote user bytes");
    require(!window.findChild<QComboBox*>("config.vprenderer.dithering"),"Tone Mapping retained the old control");
    auto* profiles=requireControl<QListWidget>(window,"config.vprenderer.scaling.profiles");
    auto* dither=requireControl<QComboBox>(window,"config.vprenderer.scaling.dithering");
    require(profiles->count()==2,"Old processing choices were not loaded into Scaling");profiles->setCurrentRow(1);
    require(dither->currentData()=="blue_noise","Migrated profile did not load its saved value");
    selectData(dither,"white_noise");save(window);
    const auto bytes=readBytes(path);require(bytes.contains("# keep deliberate choice")&&bytes.contains("keep_this: exact # custom comment"),"Migration dropped comments or unknown content");
    ConfigFile saved;require(saved.Load(path.toStdString(),ConfigFile::ReadPolicy::Fresh),"Cannot read migrated file");std::string value;
    require(!saved.TryGetString("vprenderer.hdr","dithering",value),"Hidden Tone Mapping owner remains");
    require(saved.TryGetString("vprenderer.scaling.hdr","dithering",value)&&value=="white_noise","Scaling edit was not saved");
    ConfigEditorWindow reopened(path,0,true);auto* list=requireControl<QListWidget>(reopened,"config.vprenderer.scaling.profiles");list->setCurrentRow(1);
    auto* reset=requireControl<QPushButton>(reopened,"config.vprenderer.scaling.dithering.reset_override");reset->click();
    require(requireControl<QComboBox>(reopened,"config.vprenderer.scaling.dithering")->currentData()=="off","Reset did not use migrated parent value");save(reopened);
}

void testRenderingProfileFileRoundTripRetainsOwnedOverrides()
{
    QTemporaryDir directory;const QString path=directory.filePath("roundtrip.vpprofile");
    ToneProfileFile::Profile original{"vprenderer.Exported",{{"quality","fast"},{"dithering","error_diffusion_sierra3"},
        {"display_bit_depth","output"},{"upscaler","AUTO"},{"contrast_recovery","AUTO"},{"tone_mapping","bt2390"}}};
    QString error;require(ToneProfileFile::Write(path,original,error),error.toStdString().c_str());
    ToneProfileFile::Profile read;require(ToneProfileFile::Read(path,read,error),error.toStdString().c_str());
    require(read.settings==original.settings,"Export/import changed owned overrides or preset fallback");
    const QString configPath=directory.filePath("VideoProcessor.cfg");
    QFile config(configPath);require(config.open(QIODevice::WriteOnly),"Cannot create imported fixture");
    config.write("[vprenderer.Default]\ndithering: off\n");config.write(readBytes(path));config.close();
    ConfigEditorWindow editor(configPath,0,true);QCoreApplication::processEvents();save(editor);
    ConfigFile saved;require(saved.Load(configPath.toStdString(),ConfigFile::ReadPolicy::Fresh),"Cannot load imported profile");
    std::string setting;require(saved.TryGetString("vprenderer.scaling.exported","dithering",setting)&&setting=="error_diffusion_sierra3","Imported override changed owner");
    require(saved.TryGetString("vprenderer.exported","quality",setting)&&setting=="fast","Imported fallback was flattened");
    require(saved.HasSection("vprenderer.scaling.exported"),"Imported processing is not visible in Scaling");
}

void testRenderingMenuDuplicateExportImportPreservesLegacyOwner()
{
    QTemporaryDir directory;const QString path=directory.filePath("VideoProcessor.cfg");
    QFile file(path);require(file.open(QIODevice::WriteOnly),"Cannot create profile-menu fixture");
    file.write("[vprenderer.Default]\nquality: fast\ndithering: off\n[vprenderer.Child]\nsdr_target_nits: 80\nshortcut: Ctrl+2\nupscaler: AUTO\n");file.close();
    ConfigEditorWindow window(path,0,true);QCoreApplication::processEvents();
    auto* profiles=requireControl<QListWidget>(window,"config.vprenderer.profiles");profiles->setCurrentRow(1);
    auto* menu=requireControl<QPushButton>(window,"rendererProfileMenu")->menu();require(menu,"Missing profile menu");
    const auto action=[&](const QString& text){for(auto* item:menu->actions())if(item->text()==text)return item;return static_cast<QAction*>(nullptr);};
    auto* duplicate=action("Duplicate selected");require(duplicate,"Missing duplicate action");duplicate->trigger();
    require(profiles->count()==3,"Duplicate did not create exactly one Rendering profile");
    const QString exportPath=directory.filePath("exported.vpprofile");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs,true);
    const auto answerFile=[&](const QString& selected){QTimer::singleShot(100,&window,[selected]{
        if(auto* dialog=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
            dialog->setDirectory(QFileInfo(selected).absolutePath());
            dialog->selectFile(QFileInfo(selected).fileName());
            if (auto* filename=dialog->findChild<QLineEdit*>("fileNameEdit")) filename->setText(QFileInfo(selected).fileName());
            QMetaObject::invokeMethod(dialog,"accept",Qt::QueuedConnection);
        }
    });};
    answerFile(exportPath);auto* exportAction=action("Export selected...");require(exportAction,"Missing export action");exportAction->trigger();
    ToneProfileFile::Profile exported;QString error;
    const bool exportedRead = ToneProfileFile::Read(exportPath,exported,error);
    require(exportedRead,(QStringLiteral("Export did not produce a readable profile: %1; status=%2; path=%3")
        .arg(error,requireControl<QLabel>(window,"configurationStatus")->text(),exportPath).toStdString()).c_str());
    const auto setting=[&](const char* key){for(const auto& item:exported.settings)if(item.first==QString::fromLatin1(key))return item.second;return QString();};
    require(setting("quality")=="fast" && setting("dithering").isEmpty() && setting("upscaler").isEmpty(),
        "Duplicate/export lost the resolved Rendering owner or inherited preset");
    require(setting("shortcut").isEmpty() && setting("cycle_shortcut").isEmpty(),"Export duplicated live shortcuts");
    exported.section="vprenderer.Imported";require(ToneProfileFile::Write(exportPath,exported,error),error.toStdString().c_str());
    answerFile(exportPath);auto* importAction=action("Import from file...");require(importAction,"Missing import action");importAction->trigger();
    require(profiles->count()==4,"Import did not create one independently owned Rendering profile");save(window);
    ConfigFile saved;require(saved.Load(path.toStdString(),ConfigFile::ReadPolicy::Fresh),"Cannot load menu round trip");
    std::string value;require(saved.TryGetString("vprenderer.imported","quality",value)&&value=="fast","Imported legacy preset changed");
    require(!saved.TryGetString("vprenderer.imported","dithering",value),"Imported Tone Mapping retained a hidden processing value");
    require(!saved.HasSection("vprenderer.scaling.imported"),"Import created an independently selected processing copy");
}

#include "ToneChartIntegrationTests.inc"

int run(const char* name, const std::function<void()>& test)
{
    if (!testNameFilter.isEmpty() &&
        testNameFilter.compare(QString::fromUtf8(name), Qt::CaseInsensitive) != 0)
        return 0;
    ++selectedTestsRun;
    std::cerr << "START " << name << std::endl;
    try
    {
        test();
        std::cout << "PASS " << name << std::endl;
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "FAIL " << name << ": " << error.what() << std::endl;
        return 1;
    }
}
}

int main(int argc, char** argv)
{
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) ==
        QStringLiteral("--zorder-helper"))
    {
        bool ok = false;
        const quintptr receiver = QString::fromLocal8Bit(argv[2]).toULongLong(&ok);
        return ok ? runExternalZOrderFixture(reinterpret_cast<HWND>(receiver)) : 2;
    }
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) ==
        QStringLiteral("--test"))
        testNameFilter = QString::fromLocal8Bit(argv[2]);
    QApplication application(argc, argv);
    // The offscreen plugin may not discover the system font directory.
    // Use Config's actual theme font whether or not a screenshot is requested.
    if (QApplication::platformName() == QStringLiteral("offscreen") ||
        !qEnvironmentVariable("VP_CONFIG_REVIEW_IMAGES").isEmpty())
        QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf"));
    QApplication::setStyle(VpTheme::CreateStyle());
    application.setStyleSheet(VpTheme::StyleSheet());
    int failures = 0;
    if (testNameFilter == "Tone charts real editor updates")
        failures += run("Tone charts real editor updates",testToneChartsRealEditorUpdates);
    if (testNameFilter == "Tone charts real configured profiles")
        failures += run("Tone charts real configured profiles",testToneChartsRealConfiguredProfiles);
    failures += run("Tone charts real editor warms other profiles",testToneChartsRealEditorWarmsOtherProfiles);
    failures += run("Tone charts background warm and latest request",testToneChartsBackgroundWarmAndLatestRequest);
    failures += run("Tone charts close with work pending",testToneChartsCloseWithWorkPending);
    failures += run("Tone charts stay interactive while updating",testToneChartsStayInteractiveWhileUpdating);
    failures += run("concrete video choices and canonical Scaling", testConcreteVideoChoicesAndCanonicalScaling);
    failures += run("responsive workspaces preserve edits and fit", testResponsiveWorkspacesPreserveEditsAndFit);
    failures += run("left docks restore manual choices and drawer editing", testLeftDocksRestoreManualChoicesAndDrawerEditing);
    failures += run("advanced tone mapping maximizes and restores window", testAdvancedToneMappingMaximizesAndRestoresWindow);
    failures += run("migration notice only for pending migration", testMigrationNoticeOnlyForPendingMigration);
    failures += run("Rendering menu duplicate export import preserves ownership",testRenderingMenuDuplicateExportImportPreservesLegacyOwner);
    failures += run("Rendering processing ownership save reopen and rename",testRenderingProcessingOwnershipSaveReopenAndRename);
    failures += run("Rendering profile file ownership round trip",testRenderingProfileFileRoundTripRetainsOwnedOverrides);
    failures += run("explicit preset defaults and output matching", testExplicitPresetDefaultsAndOutputMatching);
    failures += run("explicit Auto migration preserves profile choices", testExplicitAutoMigrationPreservesPerProfileChoices);
    failures += run("preset resolution precedes editor section migration", testPresetResolutionPrecedesEditorSectionMigration);
    failures += run("subtitle surrounding fill round trip", testSubtitleSurroundFillRoundTrip);
    failures += run("subtitle retired temporal fill preserves saved profiles", testSubtitleRetiredTemporalFillPreservesSavedProfiles);
    failures += run("FilmFI switch preserves fallback",testMotionFilmFiSwitch);
    failures += run("Motion preview and live playback",testMotionPreviewWithLivePlayback);
    failures += run("FilmFI advanced refresh",testFilmFiAdvancedRefresh);
    failures += run("FilmFI advanced processing",testFilmFiAdvancedProcessing);
    failures += run("FilmFI motion profile settings",testFilmFiMotionProfileSettings);
    failures += run("Motion and chroma controls persist and expose new tab",testMotionAndChromaControlsPersistAndExposeNewTab);
    failures += run("integrated updates respect local package", testIntegratedUpdatesRespectLocalPackage);
    if (!qEnvironmentVariable("VP_UPDATE_HELPER_PATH").isEmpty())
        failures += run("persistent update panel bridge", testPersistentUpdatePanelBridge);
    failures += run("update shutdown discards edits without prompt", testUpdateShutdownDiscardsEditsWithoutPrompt);
    failures += run("Tone slider drag performance", testToneSliderDragPerformance);
    failures += run("Tone mapping controls round trip", testToneMappingControls);
    failures += run("Tone slider wheel scrolls panel without editing", testToneSliderWheelScrollsPanelWithoutEditing);
    failures += run("Wheel guards all Config value controls and allows popup lists", testWheelGuardsAllConfigValueControlsAndAllowsPopupLists);
    failures += run("renderer promotion migration and cache selection", testRendererPromotionMigrationAndCacheSelection);
    failures += run("Beta tone mapping controls", testBetaToneMappingControls);
    failures += run("subtitle profile tab round trip", testSubtitleProfileTabRoundTrip);
    failures += run("Off zoom hold round trip", testOffZoomHoldRoundTrip);
    failures += run("subtitle background shape round trip and visibility", testSubtitleBackgroundShapeRoundTripAndVisibility);
    failures += run("subtitle text size reduction round trip and style visibility", testSubtitleTextSizeReductionRoundTripAndStyleVisibility);
    failures += run("subtitle HDR legacy fallback and shared modes", testSubtitleHdrLegacyFallbackAndSharedModes);
    failures += run("subtitle diagnostic survives Config save and reopen",
        testSubtitleDiagnosticSurvivesConfigSaveAndReopen);
    failures += run("Subtitle cut paste survives config save and reopen", testSubtitleCutPasteSurvivesConfigSaveAndReopen);
    failures += run("audited Boolean aliases and inherited Auto status", testAuditedBooleanAliasesAndInheritedAutoStatus);
    failures += run("invalid audited values remain actionable", testInvalidAuditedValuesRemainActionable);
    failures += run("diagnostic preset describes flags and retention default", testDiagnosticPresetDescribesFlagsAndRetentionUsesDefault);
    failures += run("omitted and Auto frame offset display ninety", testOmittedAndAutoFrameOffsetDisplayNinety);
    failures += run("unified Color Output migration and transfer round trip", testUnifiedColorOutputMigrationAndTransferRoundTrip);
    failures += run("calibrated UI defaults and derived transport", testCalibratedUiDefaultsAndDerivedTransport);
    failures += run("calibrated legacy and inherited output preserved", testCalibratedLegacyAndInheritedOutputPreserved);
    failures += run("shared profile list controller contract",
        testSharedProfileListControllerContract);
    failures += run("Limited transport gamma notice and correction", testLimitedTransportGammaNoticeAndCorrection);
    failures += run("black default and legacy Auto inheritance", testBlackDefaultAndLegacyAutoInheritance);
    failures += run("Inherited HDR target luminance validation", testInheritedHdrTargetLuminanceValidation);
    failures += run("HDR target luminance validation retains saved value",
        testHdrTargetLuminanceValidationRetainsSavedValue);
    failures += run("every page round trips", testEveryPageRoundTrips);
    failures += run("OSD screen geometry scaling round trips", testOsdScreenGeometryScalingRoundTrips);
    failures += run("Stats OSD size defaults and opt-in state", testStatsOsdSizeDefaultsAndOptInState);
    failures += run("Stats OSD size precision comments disable and reload", testStatsOsdSizePrecisionAndCommentsSurviveDisableSaveAndReload);
    failures += run("Stats OSD size legacy standard and whole-percent endpoints", testStatsOsdSizeLegacyStandardAndWholePercentEndpoints);
    failures += run("renderer section tabs stay synchronized during rapid clicks",
        testRendererSectionTabsRemainSynchronizedDuringRapidClicks);
    failures += run("empty Standard shaders can create first shader",
        testEmptyStandardShadersCanCreateFirstShader);
    failures += run("shader profile lists can return to empty without synthetic roots",
        testShaderProfileListsCanReturnToEmptyWithoutSyntheticRoots);
    failures += run("two-column cards share row height", testTwoColumnCardsShareRowHeight);
    failures += run("inherited renderer Input selectors use effective labels",
        testInheritedRendererInputSelectorsUseEffectiveLabels);
    failures += run("inherited renderer Input selectors refresh with General",
        testInheritedRendererInputSelectorsRefreshWithGeneral);
    failures += run("empty shortcuts survive NLS backend edit",
        testEmptyShortcutsSurviveNlsBackendEdit);
    failures += run("SDR gamma adjustment labels and persistence",
        testSdrGammaAdjustmentLabelsAndPersistence);
    failures += run("calibration layout preserves independent slots", testCalibrationLayoutKeepsIndependentLutSlots);
    failures += run("calibration controls follow confirmed runtime LUT", testCalibrationControlsFollowConfirmedRuntimeLut);
    failures += run("HDR target gamma loads prior input aliases", testHdrTargetGammaLoadsPriorInputAliases);
    failures += run("independent SDR LUT gamma", testIndependentSdrLutGamma);
    failures += run("calibration profile owns LUT and HDR gamma", testCalibrationProfileOwnsLutAndHdrGamma);
    failures += run("legacy Rendering color settings migrate to Color Config",
        testLegacyRendererColorSettingsMigrateToColorConfigs);
    failures += run("separated profiles do not leave shortcut shells behind",
        testSeparatedProfilesDoNotLeaveShortcutShellsBehind);
    failures += run("legacy VP input override migrates independently",
        testLegacyVpInputOverrideMigratesToIndependentPolicySection);
    failures += run("LLDV named metadata is preserved",
        testLldvNamedMetadataIsPreserved);
    failures += run("optional config sections are created when edited",
        testOptionalSectionsAreCreatedWhenEdited);
    failures += run("DV mode selector preserves LLDV settings", testDvModeSelectorPreservesLldvSettings);
    failures += run("LLDV standard profiles", testLldvStandardProfiles);
    failures += run("profile names survive rename and reopen", testProfileLabelsSurviveRenameAndReopen);
    failures += run("profile lifecycle through widgets", testProfileLifecycleThroughWidgets);
    failures += run("unrelated content remains exact", testUnrelatedContentRemainsExact);
    failures += run("scene detection defaults off and hides manual overrides",
        testSceneDetectionDefaultsOffAndHidesManualOverrides);
    failures += run("virtual shader Off option persists", testVirtualShaderOffOptionPersistsWhenConfigured);
    failures += run("disabling shader rule preserves shortcut", testDisablingShaderRulePreservesShortcut);
    failures += run("custom shader parameters expand into page scroll",
        testCustomShaderParametersExpandIntoPageScroll);
    failures += run("renderer profile sections collapse and persist", testRendererProfileSectionsCollapseAndPersist);
    failures += run("output experiments persist and restore defaults",
        testOutputExperimentsPersistAndRestoreDefaults);
    failures += run("output diagnostic preset can inherit",
        testOutputDiagnosticPresetCanInherit);
    failures += run("AR oscillation protection round trip", testArOscillationProtectionRoundTrips);
    failures += run("Auto picture alignment round trips", testAutoPictureAlignmentRoundTrips);
    failures += run("Screen Config sections and inline units", testScreenConfigSectionsAndInlineUnits);
    failures += run("queue depth legacy fallback", testQueueDepthLegacyFallback);
    failures += run("queue units and LUT controls use consistent rows",
        testQueueUnitsAndLutControlsUseConsistentRows);
    failures += run("all profile lists share active status", testAllProfileListsShareActiveStatus);
    failures += run("Motion profile marker follows activation", testMotionProfileMarkerFollowsActivation);
    failures += run("active profile markers cover relevant lists", testActiveProfileMarkersCoverRelevantLists);
    failures += run("active profile opens selected after late status and preserves edits",
        testActiveProfileOpensSelectedAfterLateStatusAndPreservesEdits);
    failures += run("active shader markers use authoritative set", testActiveShaderMarkersUseAuthoritativeSet);
    failures += run("unchanged active profile status avoids list invalidation",
        testUnchangedActiveProfileStatusDoesNotInvalidateLists);
    failures += run("active shader status rejects stale generation", testActiveShaderStatusRejectsStaleGeneration);
    failures += run("standalone Config reads live active profile status", testStandaloneConfigAcceptsLiveActiveProfileStatus);
    failures += run("LUT selector discovers installation LUT files", testLutSelectorDiscoversInstallationLutFiles);
	failures += run("inherited calibration LUT uses effective control state",
		testInheritedCalibrationLutUsesEffectiveControlState);
    failures += run("choice labels and VP Renderer name", testChoiceLabelsAndVpRendererName);
    failures += run("legacy renderer visibility defaults hidden and preserves shortcuts", testLegacyRendererVisibilityDefaultsHiddenAndPreservesShortcuts);
	failures += run("legacy renderer visibility filters existing UI immediately",
		testLegacyRendererVisibilityFiltersExistingUiImmediately);
	failures += run("General input Apply preserves backend overrides",
		testGeneralInputApplyPreservesBackendOverrides);
    failures += run("DirectShow-only input persists and General can be cleared", testDirectShowOnlyInputPersistsAndGeneralCanBeCleared);
    failures += run("native display policy round trip", testNativeDisplayPolicyRoundTrip);
    failures += run("display profile defaults and inheritance", testDisplayProfileDefaultsAndInheritance);
    failures += run("display refresh presentation defaults and round trip", testDisplayRefreshPresentationDefaultAndRoundTrip);
    failures += run("Rendering profiles show individual State rules", testRenderingProfileRulesShownOnEachProfile);
    failures += run("Variable picker", testVariablePicker);
    failures += run("Source aspect action round trip", testSourceAspectActionRoundTrip);
    failures += run("Actions State editing round trip", testActionsStateEditingRoundTrip);
    failures += run("new action starts unconfigured", testNewActionStartsUnconfigured);
    failures += run("empty actions show an empty state", testEmptyActionsShowEmptyState);
    failures += run("missing configuration can be created from editor",
        testMissingConfigurationCanBeCreatedFromEditor);
    failures += run("failed Apply retains pending settings", testFailedApplyRetainsPendingSettings);
    failures += run("Apply OK Cancel contract", testApplyOkCancelContract);
    failures += run("clean Apply is inactive without saving or notifying", testCleanApplyIsInactiveWithoutSavingOrNotifying);
    failures += run("remote Apply tracks pending settings", testRemoteApplyTracksPendingSettings);
    failures += run("target dropdown refreshes inline", testTargetDropdownRefreshesInline);
    failures += run("remote target switch keeps window responsive",
        testRemoteTargetSwitchKeepsWindowResponsive);
    failures += run("remote-only client opens its sole discovered VP",
        testRemoteOnlyAutomaticallyOpensSoleVp);
    failures += run("no-target startup is quiet", testNoTargetStartupIsQuiet);
    failures += run("offline file still offers targets", testOfflineFileStillOffersTargets);
    failures += run("unavailable RPC can return to local file",
        testUnavailableRpcCanReturnToLocalFile);
    failures += run("remembered target does not fall back to local",
        testRememberedTargetDoesNotFallBackToLocal);
    failures += run("remote-only client has no local file target",
        testRemoteOnlyClientHasNoLocalFileTarget);
    failures += run("DirectShow-only effect does not restart Alpha",
        testDirectShowOnlyEffectDoesNotRestartAlpha);
    failures += run("invalid renderer is rejected continuously",
        testInvalidRendererIsRejectedContinuously);
    failures += run("renderer discovery outage does not block profile edits",
        testRendererDiscoveryOutageDoesNotBlockProfileEdits);
    failures += run("shortcut effects are classified live",
        testShortcutEffectsAreClassifiedLive);
    failures += run("display warning and error precedence",
        testDisplayWarningAndErrorPrecedence);
    failures += run("Video Only startup default round trips",
        testVideoOnlyStartupDefaultRoundTrips);
    failures += run("remaining effect summary precedence",
        testRemainingEffectSummaryPrecedence);
    failures += run("DPI keyboard and accessibility behavior", testDpiKeyboardAndAccessibilityBehavior);
    failures += run("primary discovery selectors open on field click",
        testPrimaryDiscoverySelectorsOpenOnFieldClick);
    failures += run("ordinary edits avoid disk validation",
        testOrdinaryEditsDoNotRequireDiskValidation);
    failures += run("warm reveal grants foreground permission",
        testWarmRevealPathGrantsForegroundPermission);
    failures += run("shader profile intent survives renderer construction",
        testShaderProfileIntentIsRetainedBeforeRendererConstruction);
    failures += run("native owner preserves Qt input and popup association",
        testNativeOwnerPreservesQtInputAndPopupAssociation);
    failures += run("real configuration dropdown remains clickable",
        testRealConfigurationDropdownRemainsClickable);
    failures += run("cold hidden association delivers pending reveal",
        testColdHiddenAssociationDeliversPendingReveal);
	failures += run("stable reveal endpoint survives hidden Qt window",
		testStableRevealEndpointSurvivesHiddenQtWindow);
    failures += run("cross-thread activation avoids reverse callback deadlock",
        testCrossThreadActivationHasNoReverseCallbackDeadlock);
    failures += run("external foreground leaves Config topmost",
        testExternalForegroundLeavesConfigTopmost);
    failures += run("synthetic presentation target clamp",
        testSyntheticPresentationTargetClamp);
    failures += run("visible presentation target update moves Config",
        testVisiblePresentationTargetUpdateMovesEditor);
    failures += run("normal window architecture has no lease polling",
        testNormalWindowArchitectureHasNoLeasePolling);
    if (!testNameFilter.isEmpty() && selectedTestsRun == 0)
        return 2;
    return failures == 0 ? 0 : 1;
}
