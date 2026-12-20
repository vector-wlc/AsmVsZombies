#include "libavz.h"

std::unordered_set<void*> __ACoHandleManager::_handleSet;

void __ACoHandleManager::Resume(std::coroutine_handle<> handle) {
    _handleSet.erase(handle.address());
    auto co = std::coroutine_handle<ACoroutine::promise_type>::from_address(handle.address());
    co.resume();
    if (!co.done())
        return;
    auto exception = co.promise().exception;
    co.destroy();
    if (exception)
        std::rethrow_exception(exception);
}

void __ACoHandleManager::_ExitFight() {
    // 唤醒所有协程
    for (auto&& handle : _handleSet)
        std::coroutine_handle<>::from_address(handle).destroy();
    _handleSet.clear();
}

bool __AWait::await_ready() const {
    // 检测一下是否真的需要将协程挂起
    if (_time.wave == -1) { // pred 形式
        if (_predication())
            return true;
    } else { // time 形式
        ATime nowTime = ATime(_time.wave, ANowTime(_time.wave));
        if (nowTime.time > _time.time)
            aLogger->Warning("co_await 等待的时间为 {}, 但是现在时间已到 {}", _time, nowTime);
        if (nowTime.time >= _time.time)
            return true;
    }
    return false;
}

void __AWait::await_resume() {
    // 不在战斗界面直接抛出异常
    // 这会直接让协程停止运行
    if (AGetPvzBase()->MainObject() == nullptr || AGetPvzBase()->GameUi() != 3)
        AExitFight();
}

bool __AWait::await_suspend(std::coroutine_handle<> handle) {
    AWaitForFight();
    auto resume = [handle] { __ACoHandleManager::Resume(handle); };
    if (_time.wave == -1) { // pred 形式
        auto tickRunner = std::make_shared<ATickRunner>();
        tickRunner->Start([resume, pred = std::move(_predication), tickRunner] {
            if (pred()) {
                tickRunner->Stop();
                resume();
            }
        }, false);
    } else if (!__aOpQueueManager.Push(_time, __ABoolOperation(resume), false)) {
        return false; // 等待入战期间可能已到时，由协程自身继续执行
    }
    __ACoHandleManager::Add(handle);
    return true;
}

__AWait ACoroutine::promise_type::await_transform(int delayTime) {
    return ANowDelayTime(delayTime);
}

ACoroutine::promise_type::~promise_type() {
    aLogger->Info("协程退出");
}

void ACoFunctor::operator()() {
    if (_functor == nullptr)
        return;
    auto co = (*_functor)();
    co.SetPtr(_functor);
}
