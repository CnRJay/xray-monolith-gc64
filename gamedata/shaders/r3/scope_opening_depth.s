function normal(shader, t_base, t_second, t_detail)
	shader:begin("stub_notransform_t", "scope_opening_depth")
	: zb(false, true)
	shader:dx10texture("s_scope_opening", "$user$scope_opening")
	shader:dx10texture("rt_tempzb", "$user$temp_zb")
end
