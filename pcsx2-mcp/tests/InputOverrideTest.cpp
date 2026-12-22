#include "../../pcsx2/SIO/Pad/InputOverride.h"
#include <iostream>
#include <stdexcept>
int main()
{
	try
	{
		Pad::InputOverride state;
		std::map<std::uint32_t, float> output;
		auto apply = [&](std::uint32_t binding, float value) { output[binding] = value; };
		auto check = [](bool condition) {
			if (!condition)
				throw std::runtime_error("Input override restoration failed");
		};
		state.SetNormal(0, 0.25f, apply);
		state.SetNormal(1, 0.5f, apply);
		check(output[0] == 0.25f && output[1] == 0.5f);
		state.SetOverride({0, 1}, std::vector<std::pair<std::uint32_t, float>>{{0, 1.0f}}, apply);
		check(output[0] == 1.0f && output[1] == 0.0f);
		state.SetNormal(0, 0.75f, apply);
		state.SetNormal(1, 0.0f, apply);
		check(output[0] == 1.0f && output[1] == 0.0f);
		state.SetOverride({0, 1}, std::nullopt, apply);
		check(output[0] == 0.75f && output[1] == 0.0f);
		state.SetOverride({0, 1}, std::vector<std::pair<std::uint32_t, float>>{}, apply);
		state.SetNormal(0, 0.0f, apply);
		state.SetOverride({0, 1}, std::nullopt, apply);
		check(output[0] == 0.0f && output[1] == 0.0f);
		std::cout << "Actual pad input overlay passed\n";
		return 0;
	}
	catch (const std::exception& e)
	{
		std::cerr << e.what() << '\n';
		return 1;
	}
}
