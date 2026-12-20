#include "libavz.h"
#include <filesystem>

namespace fs = std::filesystem;

#define __ACheckASCII(path, info, ret)                                                                         \
    for (auto c : path) {                                                                                      \
        if (uint8_t(c) > 127) {                                                                                \
            if (aLogger)                                                                                       \
                aLogger->Error(info ": 路径 [{}] 含有非 ASCII 字符，请更换为纯英文路径", path);                 \
            return ret;                                                                                        \
        }                                                                                                      \
    }

A7zCompressor::A7zCompressor(const std::string& path)
    : _7zPath(path) {}

void A7zCompressor::_BeforeScript() {
    std::lock_guard lk(_lock);
    _Start();
}

bool A7zCompressor::_Start() {
    if (_compressTask || _decompressTask)
        return _isRunning && _compressTask && _decompressTask;
    _isRunning = true;
    _compressTask = std::make_unique<std::thread>([this] {
        for (;;) {
            std::string fileName;
            {
                std::unique_lock lk(_lock);
                _compressCv.wait(lk, [this] { return !_isRunning || !_compressList.empty(); });
                if (_compressList.empty())
                    return;
                fileName = _compressList.front();
            }
            std::string compressCmd;
            if (_compressCmd.empty())
                compressCmd = DEFAULT_CMD + std::to_string(_compressLevel);
            else
                compressCmd = _compressCmd;
            // aLogger->Info(_7zPath + " " + compressCmd + " \"" + _filePath + "\" \"" + fileName + "\"");
            bool ok = _RunExe(_7zPath, std::move(compressCmd) + " \"" + _filePath + "\" \"" + fileName + "\"");
            {
                std::lock_guard<std::mutex> lk(_lock);
                if (ok)
                    _compressedList.push_back(std::move(fileName));
                _compressList.pop_front();
                if (_compressList.empty()) {
                    // 压缩列表为空需要唤醒 WaitForDone
                    _waitDoneCv.notify_all();
                }
            }
        }
    });
    _decompressTask = std::make_unique<std::thread>([this] {
        for (;;) {
            Info info;
            {
                std::unique_lock lk(_lock);
                _decompressCv.wait(lk, [this] { return !_isRunning || !_decompressList.empty(); });
                if (_decompressList.empty())
                    return;
                info = _decompressList.front();
            }
            // aLogger->Info("x -aoa \"" + _filePath + "\" -o\"" + info.dstPath + "\" \"" + info.srcPath + "\"");
            bool ok = _RunExe(_7zPath, "x -aoa \"" + _filePath + "\" -o\"" + info.dstPath + "\" \"" + info.srcPath + "\"");

            {
                std::lock_guard<std::mutex> lk(_lock);

                if (ok)
                    _decompressedList.push_back(std::move(info));
                _decompressList.pop_front();
                if (_decompressList.empty()) {
                    // 解压列表为空需要唤醒 WaitForDone
                    _waitDoneCv.notify_all();
                }
            }
        }
    });
    return true;
}

void A7zCompressor::_Shutdown() {
    {
        std::lock_guard lk(_lock);
        if (!_isRunning)
            return;
        _isRunning = false;
    }
    _compressCv.notify_all();
    _decompressCv.notify_all();
    if (_compressTask && _compressTask->joinable())
        _compressTask->join();
    if (_decompressTask && _decompressTask->joinable())
        _decompressTask->join();
    std::lock_guard lk(_lock);
    _compressTask = nullptr;
    _decompressTask = nullptr;
}

std::vector<std::string> A7zCompressor::GetCompressingList() {
    std::lock_guard<std::mutex> lk(_lock);
    return {_compressList.begin(), _compressList.end()};
}

std::vector<A7zCompressor::Info> A7zCompressor::GetDecompressingList() {
    std::lock_guard<std::mutex> lk(_lock);
    return {_decompressList.begin(), _decompressList.end()};
}

std::vector<std::string> A7zCompressor::GetCompressedList() {
    std::vector<std::string> ret;
    std::lock_guard<std::mutex> lk(_lock);
    ret = std::move(_compressedList);
    _compressedList.clear();
    return ret;
}

std::vector<A7zCompressor::Info> A7zCompressor::GetDecompressedList() {
    std::vector<Info> ret;
    std::lock_guard<std::mutex> lk(_lock);
    ret = std::move(_decompressedList);
    _decompressedList.clear();
    return ret;
}

void A7zCompressor::WaitForDone() {
    for (;;) {
        std::unique_lock<std::mutex> lk(_lock);
        if (_compressList.empty() && _decompressList.empty())
            return;
        _waitDoneCv.wait(lk);
    }
}

bool A7zCompressor::IsWorking() {
    std::lock_guard<std::mutex> lk(_lock);
    return (!_compressList.empty()) || (!_decompressList.empty());
}

bool A7zCompressor::IsOk() {
    __ACheckASCII(_7zPath, "Compressor", false);
    if (_7zPath.empty())
        return false;
    return fs::exists(_7zPath);
}

void A7zCompressor::Compress(const std::string& srcPath) {
    std::lock_guard<std::mutex> lk(_lock);
    if (!_Start())
        return;
    _compressList.push_back(srcPath);
    if (_compressList.size() == 1)
        _compressCv.notify_one();
}

void A7zCompressor::Decompress(const std::string& srcPath, const std::string& dstPath) {
    std::lock_guard<std::mutex> lk(_lock);
    if (!_Start())
        return;
    _decompressList.push_back({srcPath, dstPath});
    if (_decompressList.size() == 1)
        _decompressCv.notify_one();
}

bool A7zCompressor::_RunExe(const std::string& exe, const std::string& cmd) {
    SHELLEXECUTEINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask = SEE_MASK_NOCLOSEPROCESS;
    si.lpVerb = "open";
    si.lpFile = exe.c_str();
    si.lpParameters = cmd.c_str();
    si.nShow = SW_HIDE;

    if (!ShellExecuteExA(&si) || !si.hProcess)
        return false;
    DWORD exitCode;
    bool ok = WaitForSingleObject(si.hProcess, INFINITE) == WAIT_OBJECT_0
        && GetExitCodeProcess(si.hProcess, &exitCode) && exitCode == 0;
    CloseHandle(si.hProcess);
    return ok;
}

AReplay::AReplay() {
    SetSaveDirPath("areplay");
}

void AReplay::SetSaveDirPath(const std::string& path) {
    if (_state != REST) {
        aLogger->Error("SetSaveDirPath : 请先停止回放再更改目录");
        return;
    }
    __ACheckASCII(path, "AReplay::SetSaveDirPath", );
    _savePath = fs::absolute(path).string();
    if (!fs::exists(_savePath))
        fs::create_directory(_savePath);
}

void AReplay::SetMaxSaveCnt(int64_t maxSaveCnt) {
    if (_state != REST) {
        aLogger->Error("SetMaxSaveCnt : 请先停止 Replay 的运行再设置最大保存帧数");
        return;
    }
    if (maxSaveCnt < 1) {
        aLogger->Error("SetMaxSaveCnt : 最大使用帧数必须为正数");
        return;
    }
    _maxSaveCnt = maxSaveCnt;
}

void AReplay::SetPackTickCnt(int packTickCnt) {
    if (_state != REST) {
        aLogger->Error("SetPackTickCnt : 请先停止 Replay 的运行再设置每个包的包含帧数");
        return;
    }
    if (packTickCnt < 1) {
        aLogger->Error("SetPackTickCnt : 每个包的包含帧数必须为正数");
        return;
    }
    _packTickCnt = packTickCnt;
}

bool AReplay::_BeginSession() {
    if (!_compressor)
        return true;
    if (_compressor->IsWorking()) {
        aLogger->Error("AReplay : 压缩器正在工作");
        return false;
    }
    _compressor->GetCompressedList();
    _compressor->GetDecompressedList();
    for (auto name : {_INFO_FILE_STR, _TICK_INFO_FILE_STR}) {
        auto path = fs::path(_savePath) / name;
        if (!fs::exists(path))
            _created.insert(path.string());
    }
    return true;
}

void AReplay::_TrackPack(const std::string& path) {
    if (_packs.insert(path).second && !fs::exists(path))
        _created.insert(path);
}

void AReplay::_RemovePack(std::string path) {
    if (_packs.erase(path) && _created.erase(path)) {
        std::error_code ec;
        fs::remove_all(path, ec);
        if (ec)
            aLogger->Error("AReplay : 无法清理 {}，{}", path, ec.message());
    }
}

void AReplay::_CollectPacks() {
    for (auto& path : _compressor->GetCompressedList()) {
        if (_pending.erase(path))
            _RemovePack(path);
    }
}

void AReplay::_RecordTick() {
    // record tick
    int x = AGetPvzBase()->MouseWindow()->MouseAbscissa();
    int y = AGetPvzBase()->MouseWindow()->MouseOrdinate();
    int type = AGetPvzBase()->MRef<int>(0x4B0);
    int pressType = AGetPvzBase()->MouseWindow()->MRef<int>(0xe8);
    int clock = AGetMainObject()->GameClock();
    auto&& tickInfo = _tickInfos[clock];
    switch (pressType) {
    case 0:
    case 1:
        break;
    case 2:
        pressType = -1;
        break;
    default:
        pressType = 3;
        break;
    }
    tickInfo.cursor = ACursor(x, y, type, pressType);
    tickInfo.mjClock = AGetPvzBase()->MjClock();
    tickInfo.mjPhase = AMaidCheats::Phase();
    if (clock % _recordInterval != 0)
        return;
    if (_endIdx == INT64_MAX) {
        Stop();
        return;
    }
    // record dat
    auto curPack = (_endIdx % _maxSaveCnt) / _packTickCnt;
    auto dirPath = fs::path(_savePath) / std::to_string(curPack);
    if (_compressor) {
        if (_pending.contains(dirPath.string()))
            _compressor->WaitForDone();
        _CollectPacks();
        if (_pending.contains(dirPath.string())) {
            Stop(); // 该包压缩失败，不能覆盖原文件
            return;
        }
        _TrackPack(dirPath.string());
    }
    auto fileName = fs::path(std::to_string(_endIdx % _maxSaveCnt % _packTickCnt) + ".dat");
    if (_endIdx - _startIdx >= _maxSaveCnt)
        _startIdx = _endIdx - _maxSaveCnt + 1;
    auto leftClock = clock - (_endIdx - _startIdx) * _recordInterval;
    for (auto iter = _tickInfos.begin(); iter != _tickInfos.end(); iter = _tickInfos.erase(iter))
        if (iter->first >= leftClock)
            break;

    auto filePath = dirPath / fileName;
    if (!fs::exists(dirPath))
        fs::create_directory(dirPath);
    if (fs::exists(filePath))
        fs::remove(filePath);
    AAsm::SaveGame(filePath.string());

    // 如果开启了压缩
    if (_compressor && curPack != ((_endIdx + 1) % _maxSaveCnt) / _packTickCnt) {
        _pending.insert(dirPath.string());
        _compressor->Compress(dirPath.string());
    }
    ++_endIdx;
}

void AReplay::StartRecord(int interval, int64_t startIdx) {
    if (AGetPvzBase()->GameUi() != 3) {
        aLogger->Error("StartRecord : AReplay 只能在战斗界面使用");
        return;
    }
    if (interval < 1 || startIdx < 0 || startIdx == INT64_MAX) {
        aLogger->Error("StartRecord : 间隔或起始帧无效");
        return;
    }
    if (_state != REST) {
        aLogger->Error("StartRecord : 请先停止 Replay 的运行再进行记录");
        return;
    }
    if (!_BeginSession())
        return;
    _startIdx = _endIdx = startIdx;
    _recordInterval = interval;
    _maxSavePackCnt = (_maxSaveCnt - 1) / _packTickCnt + 1;
    _lastWave = _lastRefreshCountdown = _cursorLastPressType = INT_MIN;
    _state = RECORDING;
    _tickInfos.clear();
    _tickRunner.Start([this] { _RecordTick(); }, ATickRunner::ONLY_FIGHT);
    _infoTickRunner.Start([this] {
        if (!_isShowInfo || __aGameControllor.isSkipTick())
            return;
        std::string msg = std::format("AReplay : 共录制 [{}-{}] 帧", _startIdx, _endIdx);
        _painter.Draw(AText(msg, _showPosX, _showPosY));
    },
        ATickRunner::PAINT);
}

void AReplay::SetInfoPos(int x, int y) {
    _showPosX = x;
    _showPosY = y;
}

bool AReplay::ShowOneTick(int64_t tick) {

    if (AGetPvzBase()->GameUi() != 3) {
        aLogger->Error("ShowOneTick : AReplay 只能在战斗界面使用");
        return false;
    }
    if (_state == REST) {
        aLogger->Error("ShowOneTick : 请先调用 StartPlay 或者 StartRecord 再使用此接口");
        return false;
    }
    if (tick < _startIdx || tick >= _endIdx)
        return false;

    auto offset = tick % _maxSaveCnt;
    auto dirName = fs::path(std::to_string(offset / _packTickCnt));
    auto fileName = fs::path(std::to_string(offset % _packTickCnt) + ".dat");
    auto filePath = _savePath / dirName / fileName;
    if (_compressor && !fs::is_regular_file(filePath)) {
        _compressor->WaitForDone();
        _compressor->GetDecompressedList();
        if (!fs::is_regular_file(filePath)) {
            auto path = filePath.parent_path().string();
            bool tracked = _packs.contains(path);
            _TrackPack(path);
            _compressor->Decompress((dirName / fileName).string(), _savePath);
            _compressor->WaitForDone();
            if (_compressor->GetDecompressedList().empty() || !fs::is_regular_file(filePath)) {
                if (fs::is_regular_file(filePath))
                    fs::remove(filePath);
                if (!tracked)
                    _RemovePack(path);
                return false;
            }
        }
    }
    if (!fs::is_regular_file(filePath) || fs::file_size(filePath) == 0)
        return false;
    AAsm::LoadGame(filePath.string());
    if (_state == RECORDING)
        _endIdx = tick;
    else
        _playIdx = tick;
    _infoTickRunner.GoOn();
    _ShowTickInfo();
    return true;
}

bool AReplay::_PreparePack(int64_t tick) {
    if (tick < _startIdx || tick >= _endIdx)
        return false;
    auto packIdx = tick % _maxSaveCnt / _packTickCnt;
    if (_lastPackIdx == packIdx)
        return true;
    _compressor->GetDecompressedList();
    auto dirName = std::to_string(packIdx);
    // 如果要播放的目录正在解压
    // 那么就是解压过载了
    auto decompressingList = _compressor->GetDecompressingList();
    for (auto&& path : decompressingList) {
        if (path.srcPath == dirName) {
            aLogger->Info("AReplay : 解压过载，请尝试更高的录制播放间隔以降低硬件的压力");
            return false;
        }
    }

    if (!decompressingList.empty())
        return true;

    // 如果此时发现目标目录不存在在硬盘中
    // 说明还没有解压出来，需要进行解压
    // 这种情况一般出现在开始或者继续播放的时候
    // 所以需要等待压缩对象工作完毕
    auto packPath = fs::path(_savePath) / dirName;
    if (!fs::exists(packPath)) {
        _TrackPack(packPath.string());
        _compressor->Decompress(dirName, _savePath);
        _compressor->WaitForDone();
        _compressor->GetDecompressedList();
    }
    _lastPackIdx = packIdx;

    // 如果下一个包不存在硬盘中，就提前将下一个包解压出来
    auto nextPackIdx = (packIdx + 1) % _maxSavePackCnt;
    if (nextPackIdx != packIdx) {
        dirName = std::to_string(nextPackIdx);
        auto dirPath = fs::path(_savePath) / dirName;
        if (!fs::exists(dirPath)) {
            _TrackPack(dirPath.string());
            _compressor->Decompress(dirName, _savePath);
        }
    }

    // 删除之前存在的解压文件
    auto prePackIdx = packIdx == 0 ? _maxSavePackCnt - 1 : packIdx - 1;
    if (prePackIdx != packIdx && prePackIdx != nextPackIdx) {
        auto dirPath = fs::path(_savePath) / std::to_string(prePackIdx);
        _RemovePack(dirPath.string());
    }

    return true;
}

void AReplay::_PlayTick() {
    if (AGetPvzBase()->GameUi() != 3) {
        Stop();
        return;
    }
    bool isPlay = ++_playCounter == _playInterval;
    if (isPlay)
        _playCounter = 0;

    __AGameControllor::UpdateGameObjGuard _;
    if (_isInterpolate && !isPlay) { // 如果插帧
        _ShowTickInfo();
        AAsm::GameTotalLoop();
        // 运行完成Loop之后，如果发现已经不在战斗界面，就退出
        if (AGetPvzBase()->GameUi() != 3) {
            Stop();
            return;
        }
        // 回放模式下，僵尸刷新被禁用，因此倒计时不会更新
        // 这就会导致 UpdateRefreshTime 时间混乱
        // 因此手动更新倒计时
        AGetMainObject()->RefreshCountdown() -= 1;
    }
    if (!isPlay)
        return;
    AAsm::GameTotalLoop();
    if (AGetPvzBase()->GameUi() != 3) {
        Stop();
        return;
    }
    AGetMainObject()->RefreshCountdown() -= 1;
    // 开启了压缩功能需要预先对压缩包里的内容解压
    // 并且销毁之前解压出来的内容
    int64_t tmpPlayIdx = _playIdx + 1;
    if (_compressor != nullptr) {
        if (!_PreparePack(tmpPlayIdx)) {
            Pause();
            return;
        }
    }
    if (!ShowOneTick(tmpPlayIdx))
        Pause();
}

void AReplay::_ShowTickInfo() {
    int clock = AGetMainObject()->GameClock();
    auto iter = _tickInfos.find(clock);
    if (iter != _tickInfos.end()) {
        auto&& info = iter->second;
        AGetPvzBase()->MjClock() = info.mjClock;
        AMaidCheats::Phase() = info.mjPhase;
        if (info.cursor.pressType == 0
            && _cursorLastPressType != 0 && _cursorLastPressType != INT_MIN) // 鼠标抬起
            AAsm::MouseUp(info.cursor.x, info.cursor.y, _cursorLastPressType);
        else if (info.cursor.pressType != 0 && _cursorLastPressType == 0) // 鼠标按下
            AAsm::MouseDown(info.cursor.x, info.cursor.y, info.cursor.pressType);
        _cursorLastPressType = info.cursor.pressType;
        if (_isMouseVisible) {
            _painter.Draw(info.cursor, 1);
            AAsm::MouseMove(info.cursor.x, info.cursor.y);
        }
    }

    // 播放大波的音效
    __aOpQueueManager.UpdateRefreshTime();
    int nowWave = AGetMainObject()->Wave();
    if (nowWave == AGetMainObject()->TotalWave() && AGetMainObject()->RefreshCountdown() == 0 && _lastRefreshCountdown > 0) {
        // 播放下一波来临的音效
        AAsm::PlaySample(0x45);
    }
    _lastRefreshCountdown = AGetMainObject()->RefreshCountdown();

    if (nowWave < 1 || _lastWave == nowWave)
        return;
    // 播放僵尸的出场音效
    _lastWave = nowWave;
    for (auto&& zombie : AAliveFilter<AZombie>()) {
        int type = zombie.Type();
        if (zombie.ExistTime() < 50
            && (type == AHT_14 || type == AZOMBIE || type == AQQ_16))
            AAsm::PlayZombieAppearSound(&zombie);
    }
    int nowTime = ANowTime(nowWave);
    if ((nowWave % 10 == 0 || nowWave == 1) && nowTime >= 0 && nowTime < 50) {
        // 播放僵尸大波出场警报声
        AAsm::PlaySample(3);
    }
}

void AReplay::StartPlay(int interval, int64_t startIdx) {
    if (AGetPvzBase()->GameUi() != 3) {
        aLogger->Error("StartPlay : AReplay 只能在战斗界面使用");
        return;
    }
    if (_state != REST) {
        aLogger->Error("StartPlay : 请先停止 Replay 的运行再进行播放");
        return;
    }
    if (__aGameControllor.isSkipTick()) {
        aLogger->Error("StartPlay : 请先停止帧运行再进行播放");
        return;
    }

    if (!_BeginSession())
        return;
    if (!_ReadInfo(startIdx)) {
        _ClearAllFiles();
        aLogger->Error("StartPlay : 回放索引 info.txt 缺失、损坏或起始帧超出范围");
        return;
    }
    ASetUpdateWindow(false);
    SavePvzState();
    _playCounter = 0;
    _lastPackIdx = -1;
    _lastWave = _lastRefreshCountdown = _cursorLastPressType = INT_MIN;
    _state = PLAYING;
    if (interval > 0)
        _playInterval = interval;

    // 这里 - 1 是为了修复 _PlayTick 函数中 int tmpPlayIdx = _playIdx + 1;
    // 导致的第一帧不播放的 bug
    _playIdx = _startIdx + startIdx - 1;

    _tickRunner.Start([this] {
        if (!AGameIsPaused())
            _PlayTick();
    },
        ATickRunner::GLOBAL);

    _infoTickRunner.Start([this] {
        if (!_isShowInfo)
            return;
        std::string str = std::to_string(_playIdx + 1);
        if (_endIdx != INT64_MAX)
            str += "/" + std::to_string(_endIdx);
        _painter.Draw(AText("AReplay : 播放第 " + std::move(str) + " 帧", _showPosX, _showPosY));
        // 如果检测到是暂停状态，那么显示一帧之后就暂停
        // 防止重复绘制
        if (IsPaused())
            _infoTickRunner.Pause();
    },
        ATickRunner::PAINT);
}

void AReplay::Pause() {
    _tickRunner.Pause();
}

bool AReplay::IsPaused() {
    return _tickRunner.IsPaused();
}

void AReplay::GoOn() {
    if (_state == REST)
        return;
    if (_state == PLAYING) {
        _ClearDatFiles();
        // 重置 _lastPackIdx 以让压缩对象将一个包中的存档全部解压出来
        _lastPackIdx = -1;
    }
    // 高级暂停状态下，不调用一次 _RecordTick 就丢帧了
    if (AGetPvzBase()->GameUi() == 3 && _state == RECORDING
        && __aGameControllor.isAdvancedPaused)
        _RecordTick();
    if (_state != REST) {
        _tickRunner.GoOn();
        _infoTickRunner.GoOn();
    }
}

void AReplay::Stop() {
    if (_state == REST)
        return;
    bool keepFiles = false;
    if (_state == RECORDING) {
        if (!_WriteInfo() || (_compressor && !_CompressTailFiles())) {
            keepFiles = true;
            aLogger->Error("AReplay : 录像保存或压缩失败，剩余原文件保留在 {}", _savePath);
        }
    } else if (_state == PLAYING) {
        _LoadPvzState();
    }
    _ClearAllFiles(keepFiles);
    _state = REST;
    _infoTickRunner.Stop();
    _tickRunner.Stop();
    ASetUpdateWindow(true);
}

bool AReplay::_ReadInfo(int64_t startIdx) {
    if (_compressor != nullptr) {
        _compressor->Decompress(_INFO_FILE_STR, _savePath);
        _compressor->Decompress(_TICK_INFO_FILE_STR, _savePath);
        _compressor->WaitForDone();
        auto done = _compressor->GetDecompressedList();
        if (std::none_of(done.begin(), done.end(), [](const auto& info) { return info.srcPath == _INFO_FILE_STR; }))
            return false;
    }
    auto infoFilePath = fs::path(_savePath) / _INFO_FILE_STR;
    std::ifstream infoFile(infoFilePath.c_str());
    std::unordered_map<std::string, int64_t> table;
    std::string key;
    int64_t val;
    while (infoFile >> key) {
        if (!(infoFile >> val) || !table.emplace(key, val).second)
            return false;
    }
    for (auto field : {_MAX_SAVE_CNT_KEY, _PACK_TICK_CNT_KEY, _START_IDX_KEY, _END_IDX_KEY, _RECORD_INTERVAL_KEY})
        if (!table.contains(field))
            return false;
    auto capacity = table[_MAX_SAVE_CNT_KEY], packSize = table[_PACK_TICK_CNT_KEY];
    auto begin = table[_START_IDX_KEY], end = table[_END_IDX_KEY], interval = table[_RECORD_INTERVAL_KEY];
    if (!infoFile.eof() || capacity < 1 || packSize < 1 || packSize > INT_MAX || interval < 1 || interval > INT_MAX
        || begin < 0 || end <= begin || end - begin > capacity || startIdx < 0 || startIdx >= end - begin)
        return false;
    _maxSaveCnt = capacity;
    _packTickCnt = int(packSize);
    _startIdx = begin;
    _endIdx = end;
    _playInterval = int(interval);
    _maxSavePackCnt = (capacity - 1) / packSize + 1;
    _LoadTickInfo();
    return true;
}

bool AReplay::_WriteInfo() {
    auto infoFilePath = fs::path(_savePath) / _INFO_FILE_STR;
    std::ofstream infoFile(infoFilePath.c_str());
    if (!infoFile.good())
        aLogger->Error("保存回放文件信息失败");
    else
        infoFile << _MAX_SAVE_CNT_KEY << " " << _maxSaveCnt << "\n"
                 << _PACK_TICK_CNT_KEY << " " << _packTickCnt << "\n"
                 << _START_IDX_KEY << " " << _startIdx << "\n"
                 << _END_IDX_KEY << " " << _endIdx << "\n"
                 << _RECORD_INTERVAL_KEY << " " << _recordInterval;

    infoFile.close();
    return _SaveTickInfo() && infoFile.good();
}

using AClockTickInfo = std::pair<int, AReplay::TickInfo>;

bool AReplay::_SaveTickInfo() {
    auto infoFilePath = fs::path(_savePath) / _TICK_INFO_FILE_STR;
    std::ofstream infoFile(infoFilePath.c_str(), std::ios_base::binary);
    if (!infoFile.good()) {
        aLogger->Error("保存帧信息回放文件信息失败");
    } else {
        std::vector<AClockTickInfo> tmp;
        for (auto&& e : _tickInfos)
            tmp.push_back(e);
        size_t size = tmp.size();
        infoFile.write((char*)(&size), sizeof(size));
        infoFile.write((char*)tmp.data(), size * sizeof(AClockTickInfo));
    }
    infoFile.close();
    _tickInfos.clear();
    return infoFile.good();
}

void AReplay::_LoadTickInfo() {
    _tickInfos.clear();
    auto infoFilePath = fs::path(_savePath) / _TICK_INFO_FILE_STR;
    std::ifstream infoFile(infoFilePath.c_str(), std::ios_base::binary);
    if (!infoFile.good()) {
        aLogger->Error("载入帧信息回放文件信息失败");
    } else {
        size_t size = 0;
        infoFile.read((char*)(&size), sizeof(size));
        std::vector<AClockTickInfo> tmp(size);
        infoFile.read((char*)tmp.data(), size * sizeof(AClockTickInfo));
        for (auto&& e : tmp)
            _tickInfos.insert(e);
    }
    infoFile.close();
}

void AReplay::SavePvzState() {
    _mjPhaseRecover = AMaidCheats::Phase();
    _fallingSunCodeRecover = AMRef<uint8_t>(_FALLING_SUN_ADDR);
    AMRef<uint8_t>(_FALLING_SUN_ADDR) = _NO_FALLING_SUN_CODE;
    _zombieSpawnCodeRecover = AMRef<uint8_t>(_ZOMBIE_SPAWN_ADDR);
    AMRef<uint8_t>(_ZOMBIE_SPAWN_ADDR) = _STOP_ZOMBIE_SPAWN_CODE;
    auto filePath = _savePath / fs::path(_RECOVER_DAT_STR);
    if (fs::exists(filePath))
        fs::remove(filePath);
    else if (_compressor)
        _created.insert(filePath.string());
    AAsm::SaveGame(filePath.string());
}

void AReplay::_LoadPvzState() {
    AMaidCheats::Phase() = _mjPhaseRecover;
    AMRef<uint8_t>(_FALLING_SUN_ADDR) = _fallingSunCodeRecover;
    AMRef<uint8_t>(_ZOMBIE_SPAWN_ADDR) = _zombieSpawnCodeRecover;
    if (!AGetPvzBase() || !AGetPvzBase()->MainObject() || AGetPvzBase()->GameUi() != 3)
        return;
    auto filePath = _savePath / fs::path(_RECOVER_DAT_STR);
    if (fs::exists(filePath))
        AAsm::LoadGame(filePath.string());
}

bool AReplay::_CompressTailFiles() {
    _compressor->WaitForDone();
    _CollectPacks();
    if (!_pending.empty())
        return false;
    _pending = _packs;
    _pending.insert((fs::path(_savePath) / _INFO_FILE_STR).string());
    _pending.insert((fs::path(_savePath) / _TICK_INFO_FILE_STR).string());
    for (auto& path : _pending)
        _compressor->Compress(path);
    _compressor->WaitForDone();
    for (auto& path : _compressor->GetCompressedList())
        _pending.erase(path);
    return _pending.empty();
}

void AReplay::_ClearDatFiles() {
    if (!_compressor)
        return;
    _compressor->WaitForDone();
    _compressor->GetDecompressedList();
    while (!_packs.empty())
        _RemovePack(*_packs.begin());
}

void AReplay::_ClearAllFiles(bool keepFiles) {
    if (!_compressor)
        return;
    if (keepFiles) {
        _compressor->WaitForDone();
        _compressor->GetCompressedList();
        _compressor->GetDecompressedList();
        _packs.clear();
    } else {
        _ClearDatFiles();
        for (auto& path : _created)
            fs::remove(path);
    }
    _created.clear();
    _pending.clear();
}

void AReplay::SetCompressor(AAbstractCompressor& compressor) {
    if (_state != REST) {
        aLogger->Error("SetCompressor : 请先停止回放再更改压缩对象");
        return;
    }
    _compressor = nullptr;
    if (!compressor.IsOk()) {
        if (aLogger)
            aLogger->Error("压缩对象未准备好，无法开启压缩模式");
        return;
    }
    _compressor = &compressor;
}
