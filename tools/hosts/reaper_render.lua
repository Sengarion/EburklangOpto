-- SPDX-FileCopyrightText: 2026 Holtackers
-- SPDX-License-Identifier: AGPL-3.0-only

-- Runs inside REAPER, started by reaper_check.py: builds one project per line of jobs.txt, renders it offline.
-- A line: name|format|rate|input|instances|parameter=value,...|parameter@seconds=value,...|bypass (0, 1)|again (0, 1)|wait|device (0, 1)
-- again: the project is saved, closed, opened and rendered once more as <name>-again.
-- device: 0 closes REAPER's audio device first. Then nothing has run the plugin before the render, which starts with its first block.
-- wait: seconds between the last change and the render, in which REAPER runs on as it does for a user. 0: renders at once.

local folder = os.getenv("OPTO_CHECK")
local log = io.open(folder .. "/log.txt", "w")
local function say(text) log:write(text .. "\n") log:flush() end

local function parameter(track, fx, name)
  for i = 0, reaper.TrackFX_GetNumParams(track, fx) - 1 do
    local _, found = reaper.TrackFX_GetParamName(track, fx, i)
    if found == name then return i end
  end
  error("no parameter " .. name)
end

local function render(name, rate)
  local info = reaper.GetSetProjectInfo
  info(0, "RENDER_SETTINGS", 0, true)    -- master mix
  info(0, "RENDER_BOUNDSFLAG", 1, true)  -- the whole project
  info(0, "RENDER_SRATE", rate, true)
  info(0, "RENDER_CHANNELS", 2, true)
  info(0, "RENDER_TAILFLAG", 0, true)
  info(0, "RENDER_DITHER", 0, true)
  info(0, "RENDER_NORMALIZE", 0, true)
  info(0, "RENDER_ADDTOPROJ", 0, true)
  reaper.GetSetProjectInfo_String(0, "RENDER_FILE", folder, true)
  reaper.GetSetProjectInfo_String(0, "RENDER_PATTERN", name, true)
  reaper.GetSetProjectInfo_String(0, "RENDER_FORMAT", "ZXZhdyAAAA==", true) -- WAV, 32-bit float
  reaper.Main_OnCommand(40101, 0) -- all media online
  reaper.Main_OnCommand(42230, 0) -- render with these settings, close the window
end

-- Lets REAPER go on for this long. Only inside the coroutine below.
local function wait(seconds)
  local finish = reaper.time_precise() + seconds
  while reaper.time_precise() < finish do coroutine.yield() end
end

local function run(line)
  local f = {}
  for part in (line .. "|"):gmatch("(.-)|") do f[#f + 1] = part end
  local name, format, rate, input, instances = f[1], f[2], tonumber(f[3]), f[4], tonumber(f[5])
  reaper.Main_openProject("noprompt:" .. folder .. "/empty.rpp")
  reaper.GetSetProjectInfo(0, "PROJECT_SRATE", rate, true)
  reaper.GetSetProjectInfo(0, "PROJECT_SRATE_USE", 1, true)

  if f[11] == "0" then
    reaper.Audio_Quit()
  else -- a render stops it, and REAPER starts it again in its own time
    local latest = reaper.time_precise() + 2
    while reaper.Audio_IsRunning() == 0 and reaper.time_precise() < latest do wait(0.05) end
  end

  for t = 0, instances - 1 do
    reaper.InsertTrackAtIndex(t, false)
    local track = reaper.GetTrack(0, t)
    reaper.SetOnlyTrackSelected(track)
    reaper.SetEditCurPos(0, false, false)
    reaper.InsertMedia(input, 0)
    local fx = reaper.TrackFX_AddByName(track, format .. ": Eburklang Opto", false, -1)
    if fx < 0 then error("REAPER can't find the " .. format .. " plugin") end
    local _, file = reaper.TrackFX_GetNamedConfigParm(track, fx, "fx_ident")
    say("file " .. format .. " " .. file)

    local set = {} -- a CLAP gets its values later, so they can't be read back here
    for key, value in f[6]:gmatch("([^=,]+)=([^,]+)") do
      set[key] = tonumber(value)
      reaper.TrackFX_SetParamNormalized(track, fx, parameter(track, fx, key), tonumber(value))
    end

    for key, time, value in f[7]:gmatch("([^@,]+)@([^=]+)=([^,]+)") do
      local index = parameter(track, fx, key)
      local envelope = reaper.GetFXEnvelope(track, fx, index, true)
      reaper.DeleteEnvelopePointRange(envelope, -1, 1.0e6)
      reaper.InsertEnvelopePoint(envelope, 0, set[key], 1, 0, false, true)
      reaper.InsertEnvelopePoint(envelope, tonumber(time), tonumber(value), 1, 0, false, true)
    end

    reaper.TrackFX_SetEnabled(track, fx, f[8] ~= "1")
  end

  if tonumber(f[10]) > 0 then wait(tonumber(f[10])) end
  say("device " .. reaper.Audio_IsRunning() .. " " .. name)
  render(name, rate)

  if f[9] == "1" then
    local file = folder .. "/" .. name .. ".rpp"
    reaper.Main_SaveProjectEx(0, file, 0)
    reaper.Main_openProject("noprompt:" .. folder .. "/empty.rpp")
    reaper.Main_openProject("noprompt:" .. file)
    render(name .. "-again", rate)
  end

  say("done " .. name)
end

local all = coroutine.create(function()
  for line in io.lines(folder .. "/jobs.txt") do
    local good, message = pcall(run, line)
    if not good then say("FAILED " .. line .. ": " .. tostring(message)) end
  end

  say("end " .. reaper.GetAppVersion())
end)

local function go()
  local good, message = coroutine.resume(all)
  if not good then say("FAILED " .. tostring(message)) end
  if coroutine.status(all) ~= "dead" then reaper.defer(go) end
end

go()
