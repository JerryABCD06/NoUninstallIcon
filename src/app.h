// Application controller: wires the scanner, the store and the window.
#pragma once

#include "common.h"
#include "model.h"
#include "scanner.h"
#include "store.h"
#include "ui.h"

#include <thread>

class App
{
public:
    App() = default;
    ~App();
    App(const App&) = delete;
    App& operator=(const App&) = delete;

    bool Initialize(HINSTANCE instance);

    int RunGui(int showCommand);
    int RunSilentApply();
    int RunRestoreAll();
    int RunCleanup();
    int RunSelfTest();
    int RunWatch(bool showTray = true);
    // Asks a running watcher to leave, without writing anything to disk.
    int RunStopWatcher();
    // Test helper: stops other processes running this exact executable.
    int RunStopInstances();
    void SetCapturePath(const std::wstring& path) { capturePath_ = path; }
    void SetAboutOpen(bool open) { window_.SetAboutOpen(open); }
    void SetPreviewQuery(const std::wstring& text) { window_.SetPreviewQuery(text); }
    void SetPreviewFocus(int index) { previewFocus_ = index; window_.SetPreviewFocus(index); }
    void SetPreviewScroll(int pixels) { window_.SetPreviewScroll(pixels); }
    void ScanBlocking();
    bool RenderScreenshot(const std::wstring& path, bool dark);
    bool WriteDump(const std::wstring& path);

private:
    void StartScan();
    void FinishScan();
    void MergeRecords();
    void HandleToggle(int itemIndex, bool hidden, bool undoable = true);
    // One transaction over a set of items: one save, one toast, one undo entry.
    // The uninstall-group button and the multi-selection use it.
    void HandleToggleMany(const std::vector<int>& itemIndices, bool hide);
    // The same transaction, but each item flips on its own: hidden ones are
    // restored and the visible ones are hidden (the multi-selection's "invert").
    void HandleInvertMany(const std::vector<int>& itemIndices);
    void HandleToggleActions(const std::vector<std::pair<int, bool>>& actions);
    void HandleRestoreAll();
    void HandleHideGroup(bool hide);
    void HandleAutostart(AutostartMode mode);
    void HandleOpenLocation(int itemIndex);
    void HandleUndo();
    void HandleRescan();
    int ApplyDesired(bool notify, int* failed = nullptr);
    void ShowToast(const std::wstring& text, bool undoable, ToastSeverity severity = ToastSeverity::Info);

    std::wstring capturePath_;
    int previewFocus_ = -1;
    HINSTANCE instance_ = nullptr;
    Model model_;
    Store store_;
    MainWindow window_;

    std::thread scanThread_;
    std::mutex scanMutex_;
    std::unique_ptr<ScanOutcome> pendingScan_;
    bool scanning_ = false;

    struct LastAction
    {
        std::vector<std::wstring> keys;
        std::vector<char> states;  // what was applied to each key (1 hidden, 0 shown); undo inverts it
        bool valid = false;
    } last_;
};
