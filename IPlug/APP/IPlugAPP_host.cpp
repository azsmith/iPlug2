/*
 ==============================================================================
 
 This file is part of the iPlug 2 library. Copyright (C) the iPlug 2 developers. 
 
 See LICENSE.txt for  more info.
 
 ==============================================================================
*/

#include "IPlugAPP_host.h"

#include <algorithm>
#include <functional>

#ifdef OS_WIN
#include <sys/stat.h>
#include "win32_utf8.h"
#endif

#include "IPlugLogger.h"

#include <atomic>
#include <memory>
#include <thread>

using namespace iplug;

#ifndef MAX_PATH_LEN
#define MAX_PATH_LEN 2048
#endif

#define STRBUFSZ 100

std::unique_ptr<IPlugAPPHost> IPlugAPPHost::sInstance;
UINT gSCROLLMSG;

IPlugAPPHost::IPlugAPPHost()
: mIPlug(MakePlug(InstanceInfo{this}))
{
}

IPlugAPPHost::~IPlugAPPHost()
{
  mExiting = true;

  CloseAudio();

  if (mMidiIn)
    mMidiIn->cancelCallback();

  if (mMidiOut)
    mMidiOut->closePort();
}

//static
IPlugAPPHost* IPlugAPPHost::Create()
{
  sInstance = std::make_unique<IPlugAPPHost>();
  return sInstance.get();
}

bool IPlugAPPHost::Init()
{
  mIPlug->SetHost("standalone", mIPlug->GetPluginVersion(false));
    
  if (!InitState())
    return false;
  
  TryToChangeAudioDriverType(); // will init RTAudio with an API type based on gState->mAudioDriverType
  ProbeAudioIO(); // find out what audio IO devs are available and put their IDs in the global variables gAudioInputDevs / gAudioOutputDevs
  InitMidi(); // creates RTMidiIn and RTMidiOut objects
  ProbeMidiIO(); // find out what midi IO devs are available and put their names in the global variables gMidiInputDevs / gMidiOutputDevs
  SelectMIDIDevice(ERoute::kInput, mState.mMidiInDev.Get());
  SelectMIDIDevice(ERoute::kOutput, mState.mMidiOutDev.Get());
  
  mIPlug->OnParamReset(kReset);
  mIPlug->OnActivate(true);
  
  return true;
}

bool IPlugAPPHost::OpenWindow(HWND pParent)
{
  return mIPlug->OpenWindow(pParent) != nullptr;
}

void IPlugAPPHost::CloseWindow()
{
  mIPlug->CloseWindow();
}

bool IPlugAPPHost::InitState()
{
#if defined OS_WIN
  char strPath[MAX_PATH_LEN];
  SHGetSpecialFolderPathUTF8(NULL, strPath, MAX_PATH_LEN, CSIDL_LOCAL_APPDATA, FALSE);
  mINIPath.SetFormatted(MAX_PATH_LEN, "%s\\%s\\", strPath, BUNDLE_NAME);
#elif defined OS_MAC
  mINIPath.SetFormatted(MAX_PATH_LEN, "%s/Library/Application Support/%s/", getenv("HOME"), BUNDLE_NAME);
#else
  #error NOT IMPLEMENTED
#endif

  struct stat st;

  if (stat(mINIPath.Get(), &st) == 0) // if directory exists
  {
    mINIPath.Append("settings.ini"); // add file name to path

    char buf[STRBUFSZ];
    
    if (stat(mINIPath.Get(), &st) == 0) // if settings file exists read values into state
    {
      DBGMSG("Reading ini file from %s\n", mINIPath.Get());
      
      mState.mAudioDriverType = GetPrivateProfileInt("audio", "driver", 0, mINIPath.Get());

      GetPrivateProfileString("audio", "indev", "Built-in Input", buf, STRBUFSZ, mINIPath.Get()); mState.mAudioInDev.Set(buf);
      GetPrivateProfileString("audio", "outdev", "Built-in Output", buf, STRBUFSZ, mINIPath.Get()); mState.mAudioOutDev.Set(buf);

      //audio
      mState.mAudioInChanL = GetPrivateProfileInt("audio", "in1", 1, mINIPath.Get()); // 1 is first audio input
      mState.mAudioInChanR = GetPrivateProfileInt("audio", "in2", 2, mINIPath.Get());
      mState.mAudioOutChanL = GetPrivateProfileInt("audio", "out1", 1, mINIPath.Get()); // 1 is first audio output
      mState.mAudioOutChanR = GetPrivateProfileInt("audio", "out2", 2, mINIPath.Get());
      //mState.mAudioInIsMono = GetPrivateProfileInt("audio", "monoinput", 0, mINIPath.Get());

      mState.mBufferSize = GetPrivateProfileInt("audio", "buffer", 512, mINIPath.Get());
      mState.mAudioSR = GetPrivateProfileInt("audio", "sr", 44100, mINIPath.Get());

      //midi
      GetPrivateProfileString("midi", "indev", "no input", buf, STRBUFSZ, mINIPath.Get()); mState.mMidiInDev.Set(buf);
      GetPrivateProfileString("midi", "outdev", "no output", buf, STRBUFSZ, mINIPath.Get()); mState.mMidiOutDev.Set(buf);

      mState.mMidiInChan = GetPrivateProfileInt("midi", "inchan", 0, mINIPath.Get()); // 0 is any
      mState.mMidiOutChan = GetPrivateProfileInt("midi", "outchan", 0, mINIPath.Get()); // 1 is first chan
    }

    // if settings file doesn't exist, populate with default values, otherwise overwrite
    UpdateINI();
  }
  else // folder doesn't exist - make folder and make file
  {
#if defined OS_WIN
    // folder doesn't exist - make folder and make file
    CreateDirectory(mINIPath.Get(), NULL);
    mINIPath.Append("settings.ini");
    UpdateINI(); // will write file if doesn't exist
#elif defined OS_MAC
    mode_t process_mask = umask(0);
    int result_code = mkdir(mINIPath.Get(), S_IRWXU | S_IRWXG | S_IRWXO);
    umask(process_mask);

    if (!result_code)
    {
      mINIPath.Append("settings.ini");
      UpdateINI(); // will write file if doesn't exist
    }
    else
    {
      return false;
    }
#else
  #error NOT IMPLEMENTED
#endif
  }

  return true;
}

void IPlugAPPHost::UpdateINI()
{
  char buf[STRBUFSZ]; // temp buffer for writing integers to profile strings
  const char* ini = mINIPath.Get();

  sprintf(buf, "%u", mState.mAudioDriverType);
  WritePrivateProfileString("audio", "driver", buf, ini);

  WritePrivateProfileString("audio", "indev", mState.mAudioInDev.Get(), ini);
  WritePrivateProfileString("audio", "outdev", mState.mAudioOutDev.Get(), ini);

  sprintf(buf, "%u", mState.mAudioInChanL);
  WritePrivateProfileString("audio", "in1", buf, ini);
  sprintf(buf, "%u", mState.mAudioInChanR);
  WritePrivateProfileString("audio", "in2", buf, ini);
  sprintf(buf, "%u", mState.mAudioOutChanL);
  WritePrivateProfileString("audio", "out1", buf, ini);
  sprintf(buf, "%u", mState.mAudioOutChanR);
  WritePrivateProfileString("audio", "out2", buf, ini);
  //sprintf(buf, "%u", mState.mAudioInIsMono);
  //WritePrivateProfileString("audio", "monoinput", buf, ini);

  WDL_String str;
  str.SetFormatted(32, "%i", mState.mBufferSize);
  WritePrivateProfileString("audio", "buffer", str.Get(), ini);

  str.SetFormatted(32, "%i", mState.mAudioSR);
  WritePrivateProfileString("audio", "sr", str.Get(), ini);

  WritePrivateProfileString("midi", "indev", mState.mMidiInDev.Get(), ini);
  WritePrivateProfileString("midi", "outdev", mState.mMidiOutDev.Get(), ini);

  sprintf(buf, "%u", mState.mMidiInChan);
  WritePrivateProfileString("midi", "inchan", buf, ini);
  sprintf(buf, "%u", mState.mMidiOutChan);
  WritePrivateProfileString("midi", "outchan", buf, ini);
}

long IPlugAPPHost::GetOutputLatencyFrames() const
{
  if (!mDAC || !mDAC->isStreamOpen())
    return static_cast<long>(mBufferSize);

  const long reportedLatency = mDAC->getStreamLatency();
  if (reportedLatency > 0)
    return reportedLatency;

  return static_cast<long>(mBufferSize);
}

double IPlugAPPHost::GetOutputLatencySeconds() const
{
  return mSampleRate > 0.0
    ? static_cast<double>(GetOutputLatencyFrames()) / mSampleRate
    : 0.0;
}

std::string IPlugAPPHost::GetAudioDeviceName(uint32_t deviceID) const
{
  if (!mDAC)
    return {};
  auto str = mDAC->getDeviceInfo(deviceID).name;
  std::size_t pos = str.find(':');

  if (pos != std::string::npos)
  {
    std::string subStr = str.substr(pos + 1);
    return subStr;
  }
  else
  {
    return str;
  }
}

std::optional<uint32_t> IPlugAPPHost::GetAudioDeviceID(const char* deviceNameToTest, ERoute direction) const
{
  if (!mDAC)
    return std::nullopt;
  auto deviceIDs = mDAC->getDeviceIds();
  std::optional<uint32_t> nameOnlyMatch;

  // Two devices can share a name: macOS exposes a Bluetooth headset as an input-only
  // device and an output-only device, both called e.g. "AirPods Pro". Prefer the one
  // that has channels in the direction asked for.
  for (auto deviceID : deviceIDs)
  {
    auto name = GetAudioDeviceName(deviceID);

    if (std::string_view(deviceNameToTest) == name)
    {
      const auto info = mDAC->getDeviceInfo(deviceID);
      const auto nChans = direction == ERoute::kInput ? info.inputChannels : info.outputChannels;

      if (nChans > 0)
        return deviceID;

      if (!nameOnlyMatch)
        nameOnlyMatch = deviceID;
    }
  }

  return nameOnlyMatch;
}

int IPlugAPPHost::GetMIDIPortNumber(ERoute direction, const char* nameToTest) const
{
  int start = 1;
  
  auto nameStrView = std::string_view(nameToTest);
  
  if (direction == ERoute::kInput)
  {
    if (nameStrView == OFF_TEXT) return 0;
    
  #ifdef OS_MAC
    start = 2;
    if (nameStrView == "virtual input") return 1;
  #endif
    
    for (int i = 0; i < mMidiIn->getPortCount(); i++)
    {
      if (nameStrView == mMidiIn->getPortName(i).c_str())
        return (i + start);
    }
  }
  else
  {
    if (nameStrView == OFF_TEXT) return 0;
  
  #ifdef OS_MAC
    start = 2;
    if (nameStrView == "virtual output") return 1;
  #endif
  
    for (int i = 0; i < mMidiOut->getPortCount(); i++)
    {
      if (nameStrView == mMidiOut->getPortName(i).c_str())
        return (i + start);
    }
  }
  
  return -1;
}

void IPlugAPPHost::ProbeAudioIO()
{
  mAudioInputDevIDs.clear();
  mAudioOutputDevIDs.clear();

  if (!mDAC)
    return;

  DBGMSG("\nRtAudio Version %s", RtAudio::getVersion().c_str());

  RtAudio::DeviceInfo info;

  auto deviceIDs = mDAC->getDeviceIds();

  for (auto deviceID : deviceIDs)
  {
    info = mDAC->getDeviceInfo(deviceID);

    if (info.inputChannels > 0)
    {
      mAudioInputDevIDs.push_back(deviceID);
    }
    
    if (info.outputChannels > 0)
    {
      mAudioOutputDevIDs.push_back(deviceID);
    }
    
    if (info.isDefaultInput)
    {
      mDefaultInputDev = deviceID;
    }
    
    if (info.isDefaultOutput)
    {
      mDefaultOutputDev = deviceID;
    }
  }
}

void IPlugAPPHost::ProbeMidiIO()
{
  if (!mMidiIn || !mMidiOut)
    return;
  else
  {
    // Grainsmith: clear before repopulating. Without this, repeat calls (e.g.
    // the MIDI-out feedback banner's hot-plug re-probe) duplicate every
    // device name each time, breaking single-candidate matching and the
    // prefs dialog's device combos.
    mMidiInputDevNames.clear();
    mMidiOutputDevNames.clear();

    int nInputPorts = mMidiIn->getPortCount();

    mMidiInputDevNames.push_back(OFF_TEXT);

#ifdef OS_MAC
    mMidiInputDevNames.push_back("virtual input");
#endif

    for (int i=0; i<nInputPorts; i++)
    {
      mMidiInputDevNames.push_back(mMidiIn->getPortName(i));
    }

    int nOutputPorts = mMidiOut->getPortCount();

    mMidiOutputDevNames.push_back(OFF_TEXT);

#ifdef OS_MAC
    mMidiOutputDevNames.push_back("virtual output");
#endif

    for (int i=0; i<nOutputPorts; i++)
    {
      mMidiOutputDevNames.push_back(mMidiOut->getPortName(i));
      //This means the virtual output port wont be added as an input
    }
  }
}

bool IPlugAPPHost::AudioSettingsInStateAreEqual(AppState& os, AppState& ns)
{
  if (os.mAudioDriverType != ns.mAudioDriverType) return false;
  if (std::string_view(os.mAudioInDev.Get()) != ns.mAudioInDev.Get()) return false;
  if (std::string_view(os.mAudioOutDev.Get()) != ns.mAudioOutDev.Get()) return false;
  if (os.mAudioSR != ns.mAudioSR) return false;
  if (os.mBufferSize != ns.mBufferSize) return false;
  if (os.mAudioInChanL != ns.mAudioInChanL) return false;
  if (os.mAudioInChanR != ns.mAudioInChanR) return false;
  if (os.mAudioOutChanL != ns.mAudioOutChanL) return false;
  if (os.mAudioOutChanR != ns.mAudioOutChanR) return false;
//  if (os.mAudioInIsMono != ns.mAudioInIsMono) return false;

  return true;
}

bool IPlugAPPHost::MIDISettingsInStateAreEqual(AppState& os, AppState& ns)
{
  if (std::string_view(os.mMidiInDev.Get()) != ns.mMidiInDev.Get()) return false;
  if (std::string_view(os.mMidiOutDev.Get()) != ns.mMidiOutDev.Get()) return false;
  if (os.mMidiInChan != ns.mMidiInChan) return false;
  if (os.mMidiOutChan != ns.mMidiOutChan) return false;

  return true;
}

bool IPlugAPPHost::AudioInputIsOff() const
{
#if defined OS_WIN
  // ASIO has one device for both directions, so there is no input to turn off
  if (mState.mAudioDriverType == kDeviceASIO)
    return false;
#endif
  return std::string_view(mState.mAudioInDev.Get()) == OFF_TEXT;
}

void IPlugAPPHost::ReportAudioProblem(const char* message)
{
  DBGMSG("%s\n", message);

  if (mNoIO || IsScreenshotMode())
    return;

  if (!gHWND)
  {
    mPendingAudioAlert = message; // shown once the main window is up
    return;
  }

  MessageBox(gHWND, message, "Audio", MB_OK);
}

void IPlugAPPHost::ShowPendingAudioAlert()
{
  if (mPendingAudioAlert.empty() || !gHWND)
    return;

  const std::string message = std::move(mPendingAudioAlert);
  mPendingAudioAlert.clear();
  MessageBox(gHWND, message.c_str(), "Audio", MB_OK);
}

uint32_t IPlugAPPHost::ResolveSystemSampleRate(std::optional<uint32_t> inputDeviceId, uint32_t outputDeviceId)
{
  if (!mDAC)
    return mState.mAudioSR > 0 ? mState.mAudioSR : 44100;

  // No input device (input "off"): only the output device constrains the rate
  const auto inputInfo = inputDeviceId ? mDAC->getDeviceInfo(inputDeviceId.value()) : RtAudio::DeviceInfo();
  const auto outputInfo = mDAC->getDeviceInfo(outputDeviceId);
  const bool needsInputRateMatch = inputDeviceId && GetPlug()->MaxNChannels(ERoute::kInput) > 0 && inputInfo.inputChannels > 0;

  auto supportsRate = [](const RtAudio::DeviceInfo& info, uint32_t rate) {
    for (auto supportedRate : info.sampleRates)
    {
      if (supportedRate == rate)
        return true;
    }

    return false;
  };

  auto supportsSharedRate = [&](uint32_t rate) {
    if (rate == 0)
      return false;

    if (!supportsRate(outputInfo, rate))
      return false;

    if (needsInputRateMatch && !supportsRate(inputInfo, rate))
      return false;

    return true;
  };

  const uint32_t candidates[] = {
    outputInfo.preferredSampleRate,
    inputInfo.preferredSampleRate,
    mState.mAudioSR
  };

  for (auto rate : candidates)
  {
    if (supportsSharedRate(rate))
      return rate;
  }

  for (auto rate : outputInfo.sampleRates)
  {
    if (supportsSharedRate(rate))
      return rate;
  }

  if (outputInfo.preferredSampleRate > 0)
    return outputInfo.preferredSampleRate;

  return mState.mAudioSR > 0 ? mState.mAudioSR : 44100;
}

bool IPlugAPPHost::TryToChangeAudioDriverType()
{
  if (!CloseAudio())
    return false;

  if (mDAC)
  {
    mDAC = nullptr;
  }

  // Skip RtAudio initialization in no-I/O mode or screenshot mode
  if (mNoIO || IsScreenshotMode())
    return true;

#if defined OS_WIN
  if (mState.mAudioDriverType == kDeviceASIO)
    mDAC = std::make_unique<RtAudio>(RtAudio::WINDOWS_ASIO);
  else if (mState.mAudioDriverType == kDeviceDS)
    mDAC = std::make_unique<RtAudio>(RtAudio::WINDOWS_DS);
#elif defined OS_MAC
  if (mState.mAudioDriverType == kDeviceCoreAudio)
    mDAC = std::make_unique<RtAudio>(RtAudio::MACOSX_CORE);
  //else
  //mDAC = std::make_unique<RtAudio>(RtAudio::UNIX_JACK);
#else
  #error NOT IMPLEMENTED
#endif

  if (mDAC)
  {
    mDAC->setErrorCallback(ErrorCallback);
    return true;
  }

  return false;
}

bool IPlugAPPHost::TryToChangeAudio()
{
  // Skip audio initialization in no-I/O mode or screenshot mode
  if (mNoIO || IsScreenshotMode())
    return true;

  if (!CloseAudio())
  {
    ReportAudioProblem("The previous audio device is still closing, so the new settings were not applied.\n\nWait a moment, then press Apply again in Preferences.");
    return false;
  }

  if (!mDAC)
    return false;

  const bool inputOff = AudioInputIsOff();
  std::optional<uint32_t> inputID;

  if (!inputOff)
  {
#if defined OS_WIN
    // ASIO has one device, use the output for the input ID
    inputID = GetAudioDeviceID(mState.mAudioDriverType == kDeviceASIO ? mState.mAudioOutDev.Get() : mState.mAudioInDev.Get(), ERoute::kInput);
#elif defined OS_MAC
    inputID = GetAudioDeviceID(mState.mAudioInDev.Get(), ERoute::kInput);
#else
  #error NOT IMPLEMENTED
#endif
  }
  auto outputID = GetAudioDeviceID(mState.mAudioOutDev.Get(), ERoute::kOutput);

  bool failedToFindDevice = false;
  bool resetToDefault = false;

  if (!inputOff && !inputID)
  {
    if (mDefaultInputDev)
    {
      resetToDefault = true;
      inputID = mDefaultInputDev;

      if (mAudioInputDevIDs.size())
        mState.mAudioInDev.Set(GetAudioDeviceName(inputID.value()).c_str());
    }
    else
      failedToFindDevice = true;
  }

  if (!outputID)
  {
    if (mDefaultOutputDev)
    {
      resetToDefault = true;
      outputID = mDefaultOutputDev;

      if (mAudioOutputDevIDs.size())
        mState.mAudioOutDev.Set(GetAudioDeviceName(outputID.value()).c_str());
    }
    else
      failedToFindDevice = true;
  }

  if (resetToDefault)
  {
    DBGMSG("Couldn't find previous audio device, reseting to default\n");
    UpdateINI();
  }

  if (failedToFindDevice)
    MessageBox(gHWND, "Please check the audio settings", "Error", MB_OK);

  if ((inputOff || inputID) && outputID)
  {
    auto systemSampleRate = ResolveSystemSampleRate(inputID, outputID.value());

    if (mState.mAudioSR != systemSampleRate)
    {
      mState.mAudioSR = systemSampleRate;
      UpdateINI();
    }

    const std::string outName = GetAudioDeviceName(outputID.value());
    const std::string inName = inputID ? GetAudioDeviceName(inputID.value()) : std::string(OFF_TEXT);

    if (!InitAudio(inputID, outputID.value(), systemSampleRate, mState.mBufferSize))
    {
      WDL_String msg;
      msg.SetFormatted(1024, "Audio could not be started, so there will be no sound.\n\nOutput: %s\nInput: %s\nSample rate: %u Hz\n\n%s\n\nChoose a different device in Preferences.",
                       outName.c_str(), inName.c_str(), systemSampleRate, mLastAudioError.c_str());
      ReportAudioProblem(msg.Get());
      return false;
    }

    // InitAudio falls back to another rate when the device refuses the resolved one
    const auto openedSampleRate = static_cast<uint32_t>(mSampleRate);

    if (openedSampleRate != systemSampleRate)
    {
      systemSampleRate = openedSampleRate;
      mState.mAudioSR = openedSampleRate;
      mActiveState = mState;
      UpdateINI();
    }

    // A rate this low is nearly always a Bluetooth headset in call mode, which is what
    // selecting its microphone does to it. Warn once per device pair, not on every Apply.
    if (systemSampleRate < 44100)
    {
      const std::string key = outName + "|" + inName + "|" + std::to_string(systemSampleRate);

      if (key != mLowRateWarnedFor)
      {
        mLowRateWarnedFor = key;
        WDL_String msg;
        msg.SetFormatted(1024, "Audio is running at %u Hz, which is too low for good sound.\n\nThis usually means a Bluetooth headset is in call mode because its microphone is in use.%s",
                         systemSampleRate,
                         inputOff ? "\n\nCheck that no other app, or the system sound input, is using the headset's microphone."
                                  : "\n\nIn Preferences, set Input Device to \"off\" or to a different microphone.");
        ReportAudioProblem(msg.Get());
      }
    }
    else
      mLowRateWarnedFor.clear();

    return true;
  }

  return false;
}

bool IPlugAPPHost::SelectMIDIDevice(ERoute direction, const char* pPortName)
{
  int port = GetMIDIPortNumber(direction, pPortName);

  if (direction == ERoute::kInput)
  {
    if (port == -1)
    {
      mState.mMidiInDev.Set(OFF_TEXT);
      UpdateINI();
      port = 0;
    }

    //TODO: send all notes off?
    if (mMidiIn)
    {
      mMidiIn->closePort();

      if (port == 0)
      {
        return true;
      }
  #if defined OS_WIN
      else
      {
        mMidiIn->openPort(port-1);
        return true;
      }
  #elif defined OS_MAC
      else if (port == 1)
      {
        std::string virtualMidiInputName = "To ";
        virtualMidiInputName += BUNDLE_NAME;
        mMidiIn->openVirtualPort(virtualMidiInputName);
        return true;
      }
      else
      {
        mMidiIn->openPort(port-2);
        return true;
      }
  #else
   #error NOT IMPLEMENTED
  #endif
    }
  }
  else
  {
    if (port == -1)
    {
      mState.mMidiOutDev.Set(OFF_TEXT);
      UpdateINI();
      port = 0;
    }
    
    if (mMidiOut)
    {
      //TODO: send all notes off?
      mMidiOut->closePort();
      
      if (port == 0)
        return true;
#if defined OS_WIN
      else
      {
        mMidiOut->openPort(port-1);
        return true;
      }
#elif defined OS_MAC
      else if (port == 1)
      {
        std::string virtualMidiOutputName = "From ";
        virtualMidiOutputName += BUNDLE_NAME;
        mMidiOut->openVirtualPort(virtualMidiOutputName);
        return true;
      }
      else
      {
        mMidiOut->openPort(port-2);
        return true;
      }
#else
  #error NOT IMPLEMENTED
#endif
    }
  }
  
  return false;
}

bool IPlugAPPHost::CloseAudio()
{
  // Reuse a backend only after its previous teardown has actually completed.
  if (mAudioTeardown)
  {
    if (!mAudioTeardown->done.load(std::memory_order_acquire))
      return false;
    mDAC = std::move(mAudioTeardown->dac);
    mAudioTeardown.reset();
  }
  if (!mDAC || !mDAC->isStreamOpen())
    return true;

  if (mDAC->isStreamRunning())
  {
    mAudioEnding = true;
    for (int waitedMs = 0; !mAudioDone && waitedMs < 1000; waitedMs += 10)
      Sleep(10);
  }

  // Wait for an in-flight render, not for the driver. After revocation a late
  // callback cannot touch the host, even if backend teardown never returns.
  if (mAudioLifetime)
    mAudioLifetime->Revoke();

  auto teardown = std::make_shared<AudioTeardown>();
  teardown->dac = std::move(mDAC);
  teardown->lifetime = std::move(mAudioLifetime);
  std::thread worker([teardown]() {
    if (teardown->dac->isStreamRunning())
      teardown->dac->abortStream();
    teardown->dac->closeStream();
    // closeStream has no return status in this RtAudio version. Never reuse
    // a backend that still reports an open stream. Destroy it on this worker,
    // retaining revoked userdata throughout even if its destructor wedges.
    if (teardown->dac->isStreamOpen())
      teardown->dac.reset();
    teardown->done.store(true, std::memory_order_release);
  });
  for (int waitedMs = 0; !teardown->done.load(std::memory_order_acquire) && waitedMs < 2000; waitedMs += 10)
    Sleep(10);

  if (teardown->done.load(std::memory_order_acquire))
  {
    worker.join();
    mDAC = std::move(teardown->dac);
    return true;
  }

  // The worker retains backend and revoked callback userdata. Keep completion
  // state for a later settings retry; host destruction does not invalidate it.
  mAudioTeardown = teardown;
  worker.detach();
  DBGMSG("Audio device is still closing; retry settings after it completes.\n");
  return false;
}

bool IPlugAPPHost::InitAudio(std::optional<uint32_t> inID, uint32_t outID, uint32_t sr, uint32_t iovs)
{
  mLastAudioError.clear();

  if (!CloseAudio() || !mDAC)
  {
    mLastAudioError = "The previous audio device is still closing.";
    return false;
  }

  mAudioLifetime = std::make_shared<AudioLifetime>(this);

  RtAudio::StreamParameters iParams, oParams;
  const uint32_t pluginInputChans = GetPlug()->MaxNChannels(ERoute::kInput);
  const uint32_t pluginOutputChans = GetPlug()->MaxNChannels(ERoute::kOutput);
  // No input device (input "off") opens the stream output-only; the plugin's inputs read silence
  const uint32_t requestedInputChans = inID ? pluginInputChans : 0;
  // A device with fewer outputs than the plugin (a mono Bluetooth headset in call mode) is
  // opened with what it has; the callback folds the plugin's outputs down to it.
  const uint32_t deviceOutputChans = mDAC->getDeviceInfo(outID).outputChannels;
  const uint32_t requestedOutputChans = deviceOutputChans > 0 ? std::min(pluginOutputChans, deviceOutputChans) : pluginOutputChans;

  iParams.deviceId = inID.value_or(0);
  iParams.firstChannel = 0; // TODO: flexible channel count

  oParams.deviceId = outID;
  mAudioLifetime->outputChannels = requestedOutputChans;
  oParams.nChannels = requestedOutputChans; // TODO: flexible channel count
  oParams.firstChannel = 0; // TODO: flexible channel count

  mBufferSize = iovs; // mBufferSize may get changed by stream

  DBGMSG("trying to start audio stream @ %i sr, buffer size %i\nindev = %s\noutdev = %s\ninputs = %i\noutputs = %i\n",
    sr, mBufferSize, inID ? GetAudioDeviceName(inID.value()).c_str() : OFF_TEXT, GetAudioDeviceName(outID).c_str(), requestedInputChans, oParams.nChannels);

  RtAudio::StreamOptions options;
  options.flags = RTAUDIO_NONINTERLEAVED;
  // options.streamName = BUNDLE_NAME; // JACK stream name, not used on other streams

  mBufIndex = 0;
  mSamplesElapsed = 0;
  mVecWait = 0;
  mAudioEnding = false;
  mAudioDone = false;
  mOpenedInputChans = 0;
  mOpenedOutputChans = 0;

  // Rates to try: the resolved one, then the rate the output device is running at now,
  // then its other rates from the highest down. A Bluetooth headset whose microphone is
  // held by another app lists 48 kHz but cannot leave its call-mode rate, so the
  // resolved rate times out; opening at the current rate gives sound instead of none.
  std::vector<uint32_t> rateAttempts { sr };
  {
    const auto outputInfo = mDAC->getDeviceInfo(outID);
    auto addRate = [&](uint32_t rate) {
      if (rate > 0 && std::find(rateAttempts.begin(), rateAttempts.end(), rate) == rateAttempts.end())
        rateAttempts.push_back(rate);
    };

    addRate(outputInfo.currentSampleRate);

    auto otherRates = outputInfo.sampleRates;
    std::sort(otherRates.begin(), otherRates.end(), std::greater<uint32_t>());

    for (auto rate : otherRates)
      addRate(rate);
  }

  auto tryOpenStream = [&](uint32_t inputChans, uint32_t outputChans) {
    iParams.nChannels = inputChans;
    oParams.nChannels = outputChans;
    mBufferSize = iovs; // a failed attempt may have changed it
    return mDAC->openStream(&oParams, inputChans > 0 ? &iParams : nullptr,
                            RTAUDIO_FLOAT64, sr, &mBufferSize, &AudioCallback, mAudioLifetime.get(), &options);
  };

  // Output channel counts to try: what the device reports, then mono in case that report
  // was stale (a Bluetooth headset changes channel count as it enters or leaves call mode).
  // For each: the requested inputs, then one (a mono mic on a stereo plugin), then none.
  uint32_t outputAttempts[2] = { requestedOutputChans, 1 };
  const int nOutputAttempts = requestedOutputChans > 1 ? 2 : 1;
  uint32_t inputAttempts[3] = { requestedInputChans, 1, 0 };
  const int firstInputAttempt = requestedInputChans > 1 ? 0 : (requestedInputChans == 1 ? 1 : 2);

  auto status = RtAudioErrorType::RTAUDIO_INVALID_USE;
  std::string firstError;

  for (size_t r = 0; r < rateAttempts.size() && status != RtAudioErrorType::RTAUDIO_NO_ERROR; r++)
  {
    sr = rateAttempts[r];
    bool rateRefused = false;

    for (int o = 0; o < nOutputAttempts && !rateRefused && status != RtAudioErrorType::RTAUDIO_NO_ERROR; o++)
    {
      for (int i = firstInputAttempt; i < 3 && !rateRefused && status != RtAudioErrorType::RTAUDIO_NO_ERROR; i++)
      {
        if (mDAC->isStreamOpen())
          mDAC->closeStream();

        status = tryOpenStream(inputAttempts[i], outputAttempts[o]);

        if (status != RtAudioErrorType::RTAUDIO_NO_ERROR)
        {
          mLastAudioError = mDAC->getErrorText();
          DBGMSG("Audio stream @ %u Hz with %u inputs, %u outputs failed: %s\n", sr, inputAttempts[i], outputAttempts[o], mLastAudioError.c_str());

          if (firstError.empty())
            firstError = mLastAudioError;

          // Each refused rate change costs a multi-second timeout inside RtAudio and no
          // channel count will fix it, so go straight to the next rate.
          rateRefused = mLastAudioError.find("sample rate") != std::string::npos;
        }
      }
    }
  }

  if (status != RtAudioErrorType::RTAUDIO_NO_ERROR)
  {
    mLastAudioError = firstError;
    return false;
  }

  mLastAudioError.clear();
  mSampleRate = static_cast<double>(sr);
  mIPlug->SetBlockSize(APP_SIGNAL_VECTOR_SIZE);
  mIPlug->SetSampleRate(mSampleRate);
  mIPlug->OnReset();
  mOpenedInputChans = iParams.nChannels;
  mOpenedOutputChans = oParams.nChannels;
  mAudioLifetime->outputChannels = mOpenedOutputChans;

  // The plugin always gets its full channel count. Inputs the device does not
  // have (a mono mic, or input "off") point at a silence buffer; outputs go to a
  // scratch buffer when the device has fewer channels than the plugin.
  mInputBufPtrs.Empty();
  mOutputBufPtrs.Empty();

  for (uint32_t i = 0; i < pluginInputChans; i++)
  {
    mInputBufPtrs.Add(nullptr); //will be set in callback (or silence for missing channels)
  }

  for (uint32_t i = 0; i < pluginOutputChans; i++)
  {
    mOutputBufPtrs.Add(nullptr); //will be set in callback
  }

  // Pre-allocate silence buffer for missing input channels
  mSilenceBuf.assign(std::max<size_t>(mBufferSize, APP_SIGNAL_VECTOR_SIZE), 0.0);
  mOutputScratch.assign(static_cast<size_t>(pluginOutputChans) * APP_SIGNAL_VECTOR_SIZE, 0.0);
    
  if (mDAC->startStream() != RTAUDIO_NO_ERROR)
  {
    mLastAudioError = mDAC->getErrorText();
    DBGMSG("Error starting stream: %s\n", mLastAudioError.c_str());
    return false;
  }

  mActiveState = mState;

  return true;
}

bool IPlugAPPHost::InitMidi()
{
  // Skip MIDI initialization in no-I/O mode or screenshot mode
  if (mNoIO || IsScreenshotMode())
    return true;

  try
  {
    mMidiIn = std::make_unique<RtMidiIn>();
  }
  catch (RtMidiError &error)
  {
    mMidiIn = nullptr;
    error.printMessage();
    return false;
  }

  try
  {
    mMidiOut = std::make_unique<RtMidiOut>();
  }
  catch (RtMidiError &error)
  {
    mMidiOut = nullptr;
    error.printMessage();
    return false;
  }

  mMidiIn->setCallback(&MIDICallback, this);
  mMidiIn->ignoreTypes(false, true, false );

  return true;
}

void ApplyFades(double *pBuffer, int nChans, int nFrames, bool down)
{
  for (int i = 0; i < nChans; i++)
  {
    double *pIO = pBuffer + (i * nFrames);
    
    if (down)
    {
      for (int j = 0; j < nFrames; j++)
        pIO[j] *= ((double) (nFrames - (j + 1)) / (double) nFrames);
    }
    else
    {
      for (int j = 0; j < nFrames; j++)
        pIO[j] *= ((double) j / (double) nFrames);
    }
  }
}

// static
int IPlugAPPHost::AudioCallback(void* pOutputBuffer, void* pInputBuffer, uint32_t nFrames, double streamTime, RtAudioStreamStatus status, void* pUserData)
{
  auto* lifetime = static_cast<AudioLifetime*>(pUserData);
  std::unique_lock<std::mutex> callbackLock(lifetime->mutex, std::try_to_lock);
  if (!callbackLock.owns_lock() || !lifetime->owner)
  {
    if (pOutputBuffer)
      memset(pOutputBuffer, 0, nFrames * lifetime->outputChannels * sizeof(double));
    return 2; // RtAudio abort: never dereference a revoked owner.
  }
  IPlugAPPHost* _this = lifetime->owner;

  int nins = static_cast<int>(_this->mOpenedInputChans);
  int nouts = static_cast<int>(_this->mOpenedOutputChans);
  
  double* pInputBufferD = static_cast<double*>(pInputBuffer);
  double* pOutputBufferD = static_cast<double*>(pOutputBuffer);

  // Fewer device outputs than plugin outputs: render to scratch and fold down
  const int nPluginOuts = _this->mOutputBufPtrs.GetSize();
  const bool foldDown = nouts > 0 && nouts < nPluginOuts;
  double* pScratch = _this->mOutputScratch.data();

  bool startWait = _this->mVecWait >= APP_N_VECTOR_WAIT; // wait APP_N_VECTOR_WAIT * iovs before processing audio, to avoid clicks
  bool doFade = _this->mVecWait == APP_N_VECTOR_WAIT || _this->mAudioEnding;
  
  if (startWait && !_this->mAudioDone)
  {
    if (doFade)
      ApplyFades(pInputBufferD, nins, nFrames, _this->mAudioEnding);
    
    for (int i = 0; i < nFrames; i++)
    {
      _this->mBufIndex %= APP_SIGNAL_VECTOR_SIZE;

      if (_this->mBufIndex == 0)
      {
        for (int c = 0; c < nins; c++)
        {
          _this->mInputBufPtrs.Set(c, (pInputBufferD + (c * nFrames)) + i);
        }
        // Point missing input channels at silence buffer (e.g., mono mic → stereo plugin)
        int nPluginIns = _this->mInputBufPtrs.GetSize();
        for (int c = nins; c < nPluginIns; c++)
        {
          _this->mSilenceBuf.assign(_this->mSilenceBuf.size(), 0.0);
          _this->mInputBufPtrs.Set(c, _this->mSilenceBuf.data());
        }

        if (foldDown)
        {
          for (int c = 0; c < nPluginOuts; c++)
            _this->mOutputBufPtrs.Set(c, pScratch + (c * APP_SIGNAL_VECTOR_SIZE));
        }
        else
        {
          for (int c = 0; c < nouts; c++)
          {
            _this->mOutputBufPtrs.Set(c, (pOutputBufferD + (c * nFrames)) + i);
          }
        }

        _this->mIPlug->AppProcess(_this->mInputBufPtrs.GetList(), _this->mOutputBufPtrs.GetList(), APP_SIGNAL_VECTOR_SIZE);

        _this->mSamplesElapsed += APP_SIGNAL_VECTOR_SIZE;
      }
      
      if (foldDown)
      {
        // Device channel c carries the average of plugin channels c, c + nouts, ...
        for (int c = 0; c < nouts; c++)
        {
          double sum = 0.0;
          int n = 0;

          for (int p = c; p < nPluginOuts; p += nouts, n++)
            sum += pScratch[p * APP_SIGNAL_VECTOR_SIZE + _this->mBufIndex];

          pOutputBufferD[c * nFrames + i] = (sum / n) * APP_MULT;
        }
      }
      else
      {
        for (int c = 0; c < nouts; c++)
        {
          pOutputBufferD[c * nFrames + i] *= APP_MULT;
        }
      }

      _this->mBufIndex++;
    }
    
    if (doFade)
      ApplyFades(pOutputBufferD, nouts, nFrames, _this->mAudioEnding);
    
    if (_this->mAudioEnding)
      _this->mAudioDone = true;
  }
  else
  {
    memset(pOutputBufferD, 0, nFrames * nouts * sizeof(double));
  }
  
  _this->mVecWait = std::min(_this->mVecWait + 1, uint32_t(APP_N_VECTOR_WAIT + 1));

  return 0;
}

// static
void IPlugAPPHost::MIDICallback(double deltatime, std::vector<uint8_t>* pMsg, void* pUserData)
{
  IPlugAPPHost* _this = (IPlugAPPHost*) pUserData;
  
  if (pMsg->size() == 0 || _this->mExiting)
    return;
  
  if (pMsg->size() > 3)
  {
    if (pMsg->size() > MAX_SYSEX_SIZE)
    {
      DBGMSG("SysEx message exceeds MAX_SYSEX_SIZE\n");
      return;
    }
    
    SysExData data { 0, static_cast<int>(pMsg->size()), pMsg->data() };
    
    _this->mIPlug->mSysExMsgsFromCallback.Push(data);
    return;
  }
  else if (pMsg->size())
  {
    // MIDI-in channel from the preferences: 0 is "all", 1-16 the channel. System messages
    // (0xF0 and up) carry no channel and always pass.
    const uint8_t status = pMsg->at(0);
    const uint32_t inChan = _this->mState.mMidiInChan;
    if (inChan > 0 && status < 0xF0 && (status & 0x0F) != inChan - 1)
      return;

    IMidiMsg msg;
    msg.mStatus = status;
    pMsg->size() > 1 ? msg.mData1 = pMsg->at(1) : msg.mData1 = 0;
    pMsg->size() > 2 ? msg.mData2 = pMsg->at(2) : msg.mData2 = 0;

    _this->mIPlug->mMidiMsgsFromCallback.Push(msg);
  }
}

// static
void IPlugAPPHost::ErrorCallback(RtAudioErrorType type, const std::string &errorText)
{
  std::cerr << "\nerrorCallback: " << errorText << "\n\n";
}
