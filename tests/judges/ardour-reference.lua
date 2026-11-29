-- Builds the reference session in Ardour (headless: luasession), matching tinydaw --reference:
-- argument-free; reads REF_DIR, REF_STAGE ("dry": the source alone, or "wet": with the plugins).
local dir, stage = os.getenv ("REF_DIR"), os.getenv ("REF_STAGE")
local rate, seconds, X = 48000, 4, 49037
local backend = AudioEngine:set_backend ("None (Dummy)", "", "")
assert (backend, "no dummy backend")
backend:set_sample_rate (rate)
backend:set_buffer_size (256)
AudioEngine:start (false)
local s = create_session (dir .. "/" .. stage, "ref", rate)
assert (s, "no session")
local ok, err = pcall (function ()
-- sample-exact automation: the session in audio time (musical time rounds to ticks, 12.5 samples at 120 BPM)
Session:cfg ():set_default_time_domain (Temporal.TimeDomain.AudioTime)
local tr = Session:new_audio_track (2, 2, ARDOUR.RouteGroup (), 1, "ref", -1, ARDOUR.TrackMode.Normal, true):front ()
tr:panner_shell ():set_bypassed (true)                 -- a straight wire to the master
local src = ARDOUR.LuaAPI.new_luaproc (Session, "tinydaw reference source")
assert (not src:isnil (), "no source script")
tr:add_processor_by_index (src, 0, nil, true)
if stage == "wet" or stage == "gain" then
	local gain = ARDOUR.LuaAPI.new_plugin_with_time_domain (Session, "tinydaw test vst3 gain", ARDOUR.PluginType.VST3, Temporal.TimeDomain.AudioTime, "")
	local hall = ARDOUR.LuaAPI.new_plugin_with_time_domain (Session, "Dragonfly Hall Reverb", ARDOUR.PluginType.VST3, Temporal.TimeDomain.AudioTime, "")
	assert (not gain:isnil () and not hall:isnil (), "plugins not found")
	tr:add_processor_by_index (gain, 1, nil, true)
	if stage == "wet" then tr:add_processor_by_index (hall, 2, nil, true) end   -- ("gain": the gain alone)
	local al, cl, pd = ARDOUR.LuaAPI.plugin_automation (gain, 0)
	print ("gain parameter range", pd.lower, pd.upper)
	-- (in audio time: musical time rounds to ticks, 12.5 samples at 120 BPM, and loses the step's frame)
	-- the same step as tinydaw's: -24 dB (normalized 0) until X - 1, 0 dB (0.5) from X
	cl:add (Temporal.timepos_t (0), pd.lower, false, true)
	cl:add (Temporal.timepos_t (X - 1), pd.lower, false, true)
	cl:add (Temporal.timepos_t (X), pd.lower + 0.5 * (pd.upper - pd.lower), false, true)
	local ac = gain:to_insert ():to_automatable ():automation_control (Evoral.Parameter (ARDOUR.AutomationType.PluginAutomation, 0, 0), false)
	assert (not ac:isnil (), "no automation control")
	ac:set_automation_state (ARDOUR.AutoState.Play)
end
end)
if not ok then print ("ERROR: " .. tostring (err)) end
Session:set_session_extents (Temporal.timepos_t (0), Temporal.timepos_t (seconds * rate))
Session:save_state ("", false, false, false, false, false)
io.stdout:flush ()
print ("saved", dir .. "/" .. stage)
close_session ()
