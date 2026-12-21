function normal(shader, t_base, t_second, t_detail)
	shader:begin("stub_notransform_t", "svp_gun_extract")
	: zb(false, false)
	shader:dx10texture("s_gun_image", "$user$generic0")
	shader:dx10texture("s_gun_pos", "$user$position")
	shader:dx10texture("rt_tempzb", "$user$temp_zb")
end
