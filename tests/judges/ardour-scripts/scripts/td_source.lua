ardour {
	["type"]    = "dsp",
	name        = "tinydaw reference source",
	category    = "Utility",
	license     = "MIT",
	description = [[A test signal computed from the transport position alone, so every render of it is the same: three detuned saw-like partial sets with a decaying burst every half second.]]
}

function dsp_ioconfig () return { { audio_in = 2, audio_out = 2 } } end

function dsp_run (ins, outs, n_samples)
	local rate = Session:nominal_sample_rate ()
	local start = Session:transport_sample ()
	local rolling = Session:transport_rolling ()
	local l, r = outs[1]:array (), outs[2]:array ()
	for i = 1, n_samples do
		local v, w = 0, 0
		if rolling then
			local t = (start + i - 1) / rate
			local burst = math.exp (-((t % 0.5) * 9))
			for k = 1, 6 do
				v = v + math.sin (2 * math.pi * 110 * k * t) / k
				w = w + math.sin (2 * math.pi * 110.7 * k * t + 0.3) / k
			end
			v, w = 0.18 * v * burst, 0.18 * w * burst
		end
		l[i], r[i] = v, w
	end
end
