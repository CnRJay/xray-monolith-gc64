function normal(shader, t_base, t_second, t_detail)
	shader:begin("stub_notransform_t", "svp_gun_fill")
	: zb(false, false)
	shader:dx10texture("s_fill", "$user$svp_gun_tmp")
	shader:dx10texture("rt_tempzb", "$user$temp_zb")
end
