-- boot-smoke.lua - drive 3Beans headless until Cyano3DS shows a boot marker.
--
-- Run via 3beans-headless --script port/ci/boot-smoke.lua --sd SD_IMG
--   --firm CARD/Cyano3DS.firm --boot9 ... --boot11 ... --nand ...
--   --system-type 2|1 --no-limit --timeout SECONDS
--
-- Environment:
--   CARD_DIR            staged card directory (host view, for BOOT-OK.txt probe)
--   SHOT_DIR            directory for periodic screenshots
--   MAX_FRAMES          frame cap (bounds host runtime even before --timeout)
--   SHOT_EVERY          screenshot interval in emulated frames
--   POST_VISUAL_FRAMES  extra frames after the launcher appears, so sysmon can
--                       write CYANO3DS/BOOT-OK.txt before --sd-commit mirrors it
--   CHECK_SHOT          path to port/ci/check_shot.py
--   PYTHON              python3 interpreter (default: python3)
--
-- The Lua script deliberately does not raise on a missing marker.  With a
-- plain FAT32 --sd image the guest writes CYANO3DS/BOOT-OK.txt and its logs
-- into the image, so the workflow extracts them with make-smoke-sd.sh
-- --extract before port/ci/verify-smoke.py runs.

local card = assert(os.getenv('CARD_DIR'), 'CARD_DIR required')
local shots = assert(os.getenv('SHOT_DIR'), 'SHOT_DIR required')
local checkShot = assert(os.getenv('CHECK_SHOT'), 'CHECK_SHOT required')
local python = os.getenv('PYTHON') or 'python3'
local maxFrames = tonumber(os.getenv('MAX_FRAMES') or '12000')
local shotEvery = tonumber(os.getenv('SHOT_EVERY') or '150')
local postVisual = tonumber(os.getenv('POST_VISUAL_FRAMES') or '2400')

local function mark(s)
    console:log('[boot-smoke] ' .. s)
    io.stdout:flush()
end

local function readFile(path)
    local f = io.open(path, 'rb')
    if not f then return nil end
    local s = f:read('a')
    f:close()
    return s
end

mark('card=' .. card .. ' shots=' .. shots .. ' maxFrames=' .. tostring(maxFrames) ..
     ' postVisual=' .. tostring(postVisual))
local paths = emu:getPaths()
mark('effective firm=' .. tostring(paths.effective.firm))
emu:start()
local mounted = emu:getPaths().mounted
mark('mounted firm=' .. tostring(mounted.firm) .. ' sd=' .. tostring(mounted.sd))
assert(tostring(mounted.firm) == card .. '/Cyano3DS.firm',
    'unexpected mounted FIRM: ' .. tostring(mounted.firm))

local markerPath = card .. '/CYANO3DS/BOOT-OK.txt'
local status = 'frame'
local frames = 0
local visual = false
local visualFrame = nil
local marker = false

for i = 1, maxFrames do
    status = emu:runFrame()
    frames = emu:currentFrame()
    if status ~= 'frame' then
        mark('runFrame stopped at frame=' .. frames .. ' status=' .. tostring(status))
        break
    end
    local content = readFile(markerPath)
    if content then
        mark('BOOT-OK.txt at frame=' .. frames .. ': ' .. content:gsub('\n', ' '))
        marker = true
        break
    end
    if frames % shotEvery == 0 then
        local name = string.format('frame-%05d.png', frames)
        local path = shots .. '/' .. name
        local ok, err = pcall(function() emu:screenshot(path) end)
        if ok then
            local cmd = string.format('%q %q --launcher %q', python, checkShot, path)
            local checked = os.execute(cmd)
            local shown = (checked == true)
            mark(string.format('frame=%d cycles=%d screenshot=%s launcher=%s',
                frames, emu:currentCycle(), name, tostring(shown)))
            if shown and not visual then
                visual = true
                visualFrame = frames
                emu:screenshot(shots .. '/launcher.png')
                mark('launcher visible at frame=' .. frames ..
                     '; running ' .. postVisual .. ' more frames for BOOT-OK')
            end
        else
            mark('screenshot failed at frame=' .. frames .. ': ' .. tostring(err))
        end
    end
    if visualFrame and frames - visualFrame >= postVisual then
        mark('post-visual grace elapsed at frame=' .. frames)
        break
    end
end

pcall(function() emu:screenshot(shots .. '/final.png') end)
mark(string.format('done frames=%d cycles=%d status=%s visual=%s marker=%s',
    frames, emu:currentCycle(), tostring(status), tostring(visual), tostring(marker)))
if visual or marker then
    print('BOOT-SMOKE PASS')
else
    print('BOOT-SMOKE NO-MARKER')
end
