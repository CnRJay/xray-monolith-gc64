// The weapon draws in the first 2% of the scope depth range, 0 is the masked corner
bool svp_gun_depth(float d)
{
	return d > 0.0f && d <= 0.0201f;
}
