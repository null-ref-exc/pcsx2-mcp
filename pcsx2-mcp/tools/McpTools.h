#pragma once

#include <rfl.hpp>
#include <rfl/json.hpp>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Mcp
{
	using Frames = rfl::Validator<unsigned, rfl::Minimum<1>, rfl::Maximum<36000>>;
	using Delay = rfl::Validator<unsigned, rfl::Maximum<35999>>;
	using ControllerId = rfl::Validator<unsigned, rfl::Maximum<7>>;
	using Pressure = rfl::Validator<double, rfl::Minimum<0>, rfl::Maximum<1>>;
	using Axis = rfl::Validator<double, rfl::Minimum<-1>, rfl::Maximum<1>>;
	using Speed = rfl::Validator<double, rfl::Minimum<0.1>, rfl::Maximum<10>>;
	using Slot = rfl::Validator<unsigned, rfl::Minimum<1>, rfl::Maximum<10>>;
	using Buttons = std::map<std::string, Pressure>;
	using Sticks = std::map<std::string, Axis>;

	struct EmptyArgs
	{
	};

	struct RequestArgs
	{
		std::optional<std::string> request_id;
	};

	struct IdArgs
	{
		std::string id;
	};

	struct ControllerArgs
	{
		std::optional<ControllerId> controller;
	};

	struct InputStep
	{
		Frames frames;
		std::optional<Buttons> buttons;
		std::optional<Sticks> sticks;
	};

	struct InputAction
	{
		std::optional<ControllerId> controller;
		std::optional<Frames> frames;
		std::optional<Buttons> buttons;
		std::optional<Sticks> sticks;
		std::optional<Delay> delay_frames;
		std::optional<std::vector<InputStep>> steps;
	};

	struct SendInputArgs
	{
		std::vector<InputAction> actions;
		std::optional<std::string> request_id;
	};

	struct StepArgs
	{
		Frames frames;
		std::optional<std::string> request_id;
	};

	struct BootArgs
	{
		std::string path;
		std::optional<bool> fast_boot;
		std::optional<std::string> request_id;
	};
	struct StopArgs
	{
		std::optional<bool> save_resume_state;
		std::optional<std::string> request_id;
	};

	struct DiscArgs
	{
		std::string path;
		std::optional<std::string> request_id;
	};

	struct SpeedArgs
	{
		std::optional<Speed> multiplier;
		std::optional<bool> unlimited;
		std::optional<std::string> request_id;
	};

	struct SaveArgs
	{
		std::optional<Slot> slot;
		std::optional<std::string> path;
		std::optional<bool> overwrite;
		std::optional<std::string> request_id;
	};

	struct LoadArgs
	{
		std::optional<Slot> slot;
		std::optional<std::string> path;
		std::optional<std::string> request_id;
	};

	struct GameInfo
	{
		std::string title;
		std::string serial;
		std::string path;
	};

	struct VmStatus
	{
		std::string state;
		GameInfo game;
		double speed = 1;
		bool unlimited = false;
	};

	struct ControllerInfo
	{
		unsigned id = 0;
		bool connected = false;
		std::string type;
		std::map<std::string, bool> buttons;
		std::vector<std::string> axes;
	};

	struct SaveSlotInfo
	{
		unsigned slot;
		std::string path;
		bool exists;
	};

	struct OperationResult
	{
		std::optional<std::string> path;
		std::optional<unsigned> width;
		std::optional<unsigned> height;
		std::optional<std::string> image;
		std::optional<uint64_t> frame;
		std::optional<VmStatus> status;
	};

	struct OperationInfo
	{
		std::string id;
		std::string type;
		std::string state;
		uint64_t created_frame = 0;
		std::optional<std::string> reason;
		std::optional<OperationResult> result;
		std::optional<uint64_t> completed_frames;
		std::optional<uint64_t> remaining_frames;
		std::optional<unsigned> controller;
		std::optional<uint64_t> scheduled_start_frame;
		std::optional<uint64_t> actual_start_frame;
		std::optional<size_t> step_index;
	};

	struct StatusReply
	{
		std::string state;
		GameInfo game;
		double speed;
		bool unlimited;
		uint64_t frame;
		std::vector<ControllerInfo> controllers;
		std::vector<OperationInfo> active_operations;
	};

	struct ObserveReply
	{
		std::string state;
		uint64_t frame;
		unsigned width;
		unsigned height;
	};

	struct SaveStatesReply
	{
		std::vector<SaveSlotInfo> slots;
	};

	struct OperationIdReply
	{
		std::string operation_id;
	};

	struct OperationIdsReply
	{
		std::vector<std::string> operation_ids;
	};

	struct CancelledReply
	{
		unsigned cancelled;
	};

	struct StateReply
	{
		std::string state;
	};

} // namespace Mcp
