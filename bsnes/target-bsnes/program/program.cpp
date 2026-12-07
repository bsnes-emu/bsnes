#include "../bsnes.hpp"
#include "platform.cpp"
#include "game.cpp"
#include "game-pak.cpp"
#include "game-rom.cpp"
#include "paths.cpp"
#include "states.cpp"
#include "movies.cpp"
#include "rewind.cpp"
#include "video.cpp"
#include "audio.cpp"
#include "input.cpp"
#include "utility.cpp"
#include "patch.cpp"
#include "hacks.cpp"
#include "filter.cpp"
#include "viewport.cpp"
Program program;

auto Program::startLog() -> void {
  if(loggingActive) return;

  auto stamp = chrono::local::timeinfo();
  logLocation = {
    Path::program(), "log_",
    pad(stamp.year, 4, '0'), pad(stamp.month, 2, '0'), pad(stamp.day, 2, '0'), '_',
    pad(stamp.hour, 2, '0'), pad(stamp.minute, 2, '0'), pad(stamp.second, 2, '0'),
    ".txt"
  };

  #if defined(PLATFORM_WINDOWS)
  originalStdoutDescriptor = _dup(_fileno(stdout));
  originalStderrDescriptor = _dup(_fileno(stderr));
  logFile = _wfopen(utf16_t(logLocation), L"w");
  if(!logFile) return;
  logDescriptor = _fileno(logFile);
  _dup2(logDescriptor, _fileno(stdout));
  _dup2(logDescriptor, _fileno(stderr));
  setvbuf(stdout, nullptr, _IONBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);
  loggingActive = true;
  writeLog(string{"[log] started: ", logLocation, "\n"});
  #else
  logFile = fopen(logLocation, "w");
  if(!logFile) return;
  logDescriptor = fileno(logFile);
  originalStdoutDescriptor = dup(fileno(stdout));
  originalStderrDescriptor = dup(fileno(stderr));
  dup2(logDescriptor, fileno(stdout));
  dup2(logDescriptor, fileno(stderr));
  setvbuf(stdout, nullptr, _IONBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);
  loggingActive = true;
  writeLog(string{"[log] started: ", logLocation, "\n"});
  #endif
}

auto Program::stopLog() -> void {
  if(!loggingActive) return;

  writeLog(string{"[log] stopped: ", logLocation, "\n"});
  #if defined(PLATFORM_WINDOWS)
  _dup2(originalStdoutDescriptor, _fileno(stdout));
  _dup2(originalStderrDescriptor, _fileno(stderr));
  fflush(logFile);
  fclose(logFile);
  _close(originalStdoutDescriptor);
  _close(originalStderrDescriptor);
  #else
  dup2(originalStdoutDescriptor, fileno(stdout));
  dup2(originalStderrDescriptor, fileno(stderr));
  fflush(logFile);
  fclose(logFile);
  close(originalStdoutDescriptor);
  close(originalStderrDescriptor);
  #endif

  logFile = nullptr;
  originalStdoutDescriptor = -1;
  originalStderrDescriptor = -1;
  logDescriptor = -1;
  loggingActive = false;
}

auto Program::create() -> void {
  Emulator::platform = this;
  if(settings.general.log) startLog();

  presentation.create();
  presentation.setVisible();
  presentation.viewport.setFocused();

  settingsWindow.create();
  videoSettings.create();
  audioSettings.create();
  inputSettings.create();
  hotkeySettings.create();
  pathSettings.create();
  emulatorSettings.create();
  enhancementSettings.create();
  compatibilitySettings.create();
  driverSettings.create();

  toolsWindow.create();
  cheatFinder.create();
  cheatDatabase.create();
  cheatWindow.create();
  cheatEditor.create();
  stateWindow.create();
  stateManager.create();
  manifestViewer.create();

  if(settings.general.crashed) {
    MessageDialog(
      "Driver crash detected. Hardware drivers have been disabled.\n"
      "Please reconfigure drivers in the advanced settings panel."
    ).setAlignment(*presentation).information();
    settings.video.driver = "None";
    settings.audio.driver = "None";
    settings.input.driver = "None";
  }

  settings.general.crashed = true;
  settings.save();
  updateVideoDriver(presentation);
  updateAudioDriver(presentation);
  updateInputDriver(presentation);
  settings.general.crashed = false;
  settings.save();

  driverSettings.videoDriverChanged();
  driverSettings.audioDriverChanged();
  driverSettings.inputDriverChanged();

  if(gameQueue) load();
  if(startFullScreen && emulator->loaded()) {
    toggleVideoFullScreen();
  }
  Application::onMain({&Program::main, this});
}

auto Program::main() -> void {
  updateStatus();
  video.poll();

  if(Application::modal()) {
    audio.clear();
    return;
  }

  inputManager.poll();
  inputManager.pollHotkeys();

  static bool previouslyInactive = true;
  bool currentlyInactive = inactive();

  // check if emulator has transitioned from active to inactive or vice versa
  if(previouslyInactive != currentlyInactive) {
    previouslyInactive = currentlyInactive;
    Application::setScreenSaver(currentlyInactive || settings.general.screenSaver);
  }

  if(currentlyInactive) {
    audio.clear();
    usleep(20 * 1000);
    if(settings.emulator.runAhead.frames == 0) viewportRefresh();
    return;
  }

  rewindRun();

  if(!settings.emulator.runAhead.frames || fastForwarding || rewinding) {
    emulator->run();
  } else {
    emulator->setRunAhead(true);
    emulator->run();
    auto state = emulator->serialize(0);
    if(settings.emulator.runAhead.frames >= 2) emulator->run();
    if(settings.emulator.runAhead.frames >= 3) emulator->run();
    if(settings.emulator.runAhead.frames >= 4) emulator->run();
    emulator->setRunAhead(false);
    emulator->run();
    state.setMode(serializer::Mode::Load);
    emulator->unserialize(state);
  }

  if(emulatorSettings.autoSaveMemory.checked()) {
    auto currentTime = chrono::timestamp();
    if(currentTime - autoSaveTime >= settings.emulator.autoSaveMemory.interval) {
      autoSaveTime = currentTime;
      emulator->save();
    }
  }
}

auto Program::quit() -> void {
  //make closing the program feel more responsive
  presentation.setVisible(false);
  Application::processEvents();

  //in case the emulator was closed prior to initialization completing:
  settings.general.crashed = false;

  unload();
  settings.save();
  video.reset();
  audio.reset();
  input.reset();
  stopLog();

  #if defined(PLATFORM_WINDOWS)
  //in rare cases, when Application::exit() calls exit(0), a crash may occur.
  auto processID = GetCurrentProcessId();
  auto handle = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, true, processID);
  TerminateProcess(handle, 0);
  #endif

  Application::exit();
}

auto Program::writeLog(string text) -> void {
  if(!loggingActive || !logFile) return;
  fwrite(text.data(), 1, text.size(), logFile);
  fflush(logFile);
}
