#include "libavz.h"
#include <filesystem>

void AAbstractLogger::_BeforeScript() {
    _pattern = "#";
    _headerStyle = "[{wave}, {time}][{level}] ";
}

void AAbstractLogger::_Replace(std::string& content, std::string_view pattern, std::string_view replaceStr) {
    if (pattern.empty())
        return;
    size_t idx = 0;
    while (true) {
        idx = content.find(pattern, idx);
        if (idx == std::string::npos)
            break;
        content.replace(idx, pattern.size(), replaceStr);
        idx += replaceStr.size();
    }
}

std::string AAbstractLogger::_CreateHeader(ALogLevel level) {
    std::string headerFormat = _headerStyle;
    _Replace(headerFormat, _pattern + "wave", "{0}");
    _Replace(headerFormat, "{wave", "{0");
    _Replace(headerFormat, _pattern + "time", "{1}");
    _Replace(headerFormat, "{time", "{1");
    _Replace(headerFormat, _pattern + "level", "{2}");
    _Replace(headerFormat, "{level", "{2");
    _Replace(headerFormat, _pattern + "flag", "{3}");
    _Replace(headerFormat, "{flag", "{3");
    ATime now = ANowTime(false);
    int flag = AGetMainObject() ? AGetMainObject()->CompletedRounds() * 2 : 0;
    return std::vformat(headerFormat, std::make_format_args(now.wave, now.time, _levelStr[int(level)], flag));
}

// 日志文件统一使用带 BOM 的 UTF-8 编码
// 这样日志内容不受系统语言（系统默认代码页）的影响，在任何语言的系统上都不会乱码或丢失
static constexpr std::string_view __A_UTF8_BOM = "\xEF\xBB\xBF";

// 旧版本按系统默认代码页写入日志
// 追加写入前将这样的旧文件转换为带 BOM 的 UTF-8，避免同一个文件内混用两种编码
// 转换失败或者文件过大时，原文件保持不变
static void __AConvertLogFileToUtf8(const std::filesystem::path& path) {
    constexpr std::uintmax_t maxSize = 32 * 1024 * 1024; // 转换时需要将整个文件读入内存，过大的文件不转换
    std::error_code ec;
    auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > maxSize) // 文件不存在、为空或者过大
        return;
    std::ifstream inFile(path, std::ios::in | std::ios::binary);
    char head[3] = {};
    inFile.read(head, sizeof(head));
    if (std::string_view(head, inFile.gcount()) == __A_UTF8_BOM) // 已经是带 BOM 的 UTF-8
        return;
    inFile.clear();
    inFile.seekg(0);
    std::string content(size, '\0');
    inFile.read(content.data(), content.size());
    if (inFile.gcount() != std::streamsize(content.size())) // 读取失败
        return;
    inFile.close();
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, content.c_str(), content.length(), NULL, 0) == 0) {
        // 不是合法的 UTF-8，按系统默认代码页解码
        std::wstring wstr;
        wstr.resize(MultiByteToWideChar(CP_ACP, 0, content.c_str(), content.length(), NULL, 0));
        MultiByteToWideChar(CP_ACP, 0, content.c_str(), content.length(), wstr.data(), wstr.size());
        content = AWStrToStr(wstr);
    }
    // 先写入临时文件，写入成功后再替换原文件
    auto tmpPath = path;
    tmpPath += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream outFile(tmpPath, std::ios::out | std::ios::binary | std::ios::trunc);
    outFile << __A_UTF8_BOM << content;
    outFile.close();
    bool isOk = !outFile.fail();
    if (isOk) {
        std::filesystem::rename(tmpPath, path, ec);
        isOk = !ec;
    }
    if (!isOk)
        std::filesystem::remove(tmpPath, ec);
}

// fileName 为 UTF-8 编码，使用宽字符路径打开，文件名含有非 ASCII 字符时也能得到正确的文件名
static bool __AOpenLogFile(std::ofstream& outFile, const std::string& fileName, std::ios_base::openmode mode) {
    std::filesystem::path path(AStrToWstr(fileName));
    if (mode & std::ios::app)
        __AConvertLogFileToUtf8(path);
    outFile.open(path, mode);
    if (!outFile.good())
        return false;
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) == 0 && !ec) { // 新文件
        outFile << __A_UTF8_BOM;
        outFile.flush();
    }
    return true;
}

void ALogger<AFile>::_Output(ALogLevel level, std::string&& str) {
    if (_outFile.good()) {
        _outFile << str;
        _outFile.flush();
    }
}

void ALogger<AFile>::_BeforeScript() {
    AAbstractLogger::_BeforeScript();
    if (!_outFile.is_open()) {
        if (!__AOpenLogFile(_outFile, _fileName, std::ios::out | std::ios::app) && aLogger != this) {
            aLogger->Error("无法打开 {}", _fileName);
            return;
        }
    }
}

void ALogger<AFile>::_ExitFight() {
    _outFile.close();
}

// 清除文件中的所有内容
bool ALogger<AFile>::Clear() {
    if (!_outFile.good())
        return false;
    _outFile.close();
    if (!__AOpenLogFile(_outFile, _fileName, std::ios::out)) {
        if (aLogger && aLogger != this)
            aLogger->Error("无法打开 {}", _fileName);
        return false;
    }
    return true;
}

void ALogger<AConsole>::_Output(ALogLevel level, std::string&& str) {
    SetConsoleTextAttribute(_handle, _color[int(level)]);
    // 直接以 UTF-16 写入控制台，不受系统语言和控制台代码页的影响
    auto wstr = AStrToWstr(str);
    DWORD written = 0;
    if (!WriteConsoleW(_handle, wstr.c_str(), wstr.size(), &written, NULL))
        WriteFile(_handle, str.c_str(), str.size(), &written, NULL); // 输出被重定向到文件或管道时，写入 UTF-8
    SetConsoleTextAttribute(_handle, FOREGROUND_GREEN | FOREGROUND_RED | FOREGROUND_BLUE);
}

ALogger<APvzGui>::ALogger() {
    _textColors[0] = AArgb(0xff, 0xff, 0xff, 0xff); // white
    _textColors[1] = AArgb(0xff, 0, 0xff, 0);       // green
    _textColors[2] = AArgb(0xff, 0xff, 0xff, 0);    // yellow
    _textColors[3] = AArgb(0xff, 0xff, 0, 0);       // red
    _rectColors[0] = AArgb(0xaf, 0, 0, 0);
    _rectColors[1] = AArgb(0xaf, 0, 0, 0);
    _rectColors[2] = AArgb(0xaf, 0, 0, 0);
    _rectColors[3] = AArgb(0xaf, 0, 0, 0);
    _remainTime = 500; // 控制显示的持续时间
    _pixelDisplay = {10, 500};
}

void ALogger<APvzGui>::_Output(ALogLevel level, std::string&& str) {
    int lineCnt = !str.empty() && str.back() != '\n';
    for (auto c : str)
        lineCnt += (c == '\n');
    _curBottom += lineCnt * _painter.GetFontSize();
    int globalClock = AGetMainObject()->GlobalClock();
    _displayList.push_back({level, std::move(str), globalClock, lineCnt});
}

void ALogger<APvzGui>::_ShowTick() {
    int globalClock = AGetMainObject()->GlobalClock();
    int x = _pixelDisplay.x;
    int y = _pixelDisplay.y;
    int eraseCnt = _displayList.size();
    bool canDraw = eraseCnt && __ABasicPainter::IsOpen3dAcceleration();
    for (auto iter = _displayList.rbegin(); iter != _displayList.rend(); ++iter, --eraseCnt) {
        if (iter->gameClock + _remainTime < globalClock) // 持续时间到，需要删除
            break;
        if (!canDraw)
            continue;
        y -= _painter.GetFontSize() * iter->lineCnt;
        _painter.SetTextColor(_textColors[int(iter->level)]);
        _painter.SetRectColor(_rectColors[int(iter->level)]);
        _painter.Draw(AText(iter->str, x, y + _curBottom));
    }
    for (int i = 0; i < eraseCnt; ++i)
        _displayList.pop_front();
    if (_curBottom != 0) {
        _curBottom -= _transitSpeed;
        _curBottom = std::clamp(_curBottom, 0, INT_MAX);
    }
}

void ALogger<APvzGui>::_BeforeScript() {
    AAbstractLogger::_BeforeScript();
    _curBottom = 0;
    _displayList.clear();
    _tickRunner = std::make_shared<ATickRunner>([this] { _ShowTick(); }, ATickRunner::GLOBAL);
}

void ALogger<AMsgBox>::_Output(ALogLevel level, std::string&& str) {
    AMsgBox::Show(str);
}

void ALogger<AMsgBox>::_BeforeScript() {
    AAbstractLogger::_BeforeScript();
}

bool ALogger<AConsole>::_isAllocateConsole = false;

ALogger<AConsole>::ALogger() {
    ++_consoleUsers;
    if (!_isAllocateConsole && AllocConsole()) {
        _isAllocateConsole = true;
        SetConsoleTitle(TEXT("AConsole"));
        freopen("CON", "w", stdout);
        setlocale(LC_ALL, "chs");
    }
    _color[0] = FOREGROUND_GREEN | FOREGROUND_RED | FOREGROUND_BLUE; // white
    _color[1] = FOREGROUND_GREEN;                                    // green
    _color[2] = FOREGROUND_RED | FOREGROUND_GREEN;                   // yellow
    _color[3] = FOREGROUND_RED;                                      // red

    // 完成后，无需使用 CloseHandle 释放此句柄
    _handle = GetStdHandle(STD_OUTPUT_HANDLE);
}

ALogger<AConsole>::~ALogger() {
    if (--_consoleUsers == 0 && _isAllocateConsole) {
        fclose(stdout);
        _isAllocateConsole = false;
        FreeConsole();
    }
}
