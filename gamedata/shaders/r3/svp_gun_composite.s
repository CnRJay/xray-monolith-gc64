function normal(shader, t_base, t_second, t_detail)
	shader:begin("stub_notransform_t", "svp_gun_composite")
	: blend(true, blend.one, blend.invsrcalpha)
	: zb(false, false)
	shader:dx10texture("s_gun", "$user$svp_gun_blur")
	shader:dx10sampler("smp_base")
end
