#include "pch.h"
#include "McpTools.h"
#include "server/McpServer.h"
#include "server/Typed.h"
#include "control/McpControl.h"

namespace Mcp
{
	void RegisterAll(ToolRegistrar& registry, const std::shared_ptr<Control>& control)
	{
		const ToolOptions readCpu{ExecutionThread::CpuThread, std::chrono::seconds(10), true, false};
		const ToolOptions readWorker{ExecutionThread::WorkerThread, std::chrono::seconds(10), true, false};
		const ToolOptions observe{ExecutionThread::WorkerThread, std::chrono::seconds(16), true, false};
		const ToolOptions mutation{ExecutionThread::CpuThread, std::chrono::seconds(10), false, false};

		registry.Register<EmptyArgs, StatusReply>(
			"get_status",
			"Read game state, frame, speed, controllers with available buttons and axes, and active operations.",
			[control](const EmptyArgs&) { return control->GetStatus(); }, readCpu);

		registry.Register<EmptyArgs, ToolReply<ObserveReply>>(
			"observe",
			"Capture the current game frame as PNG without pausing. Returns the image directly; unavailable during a VM operation.",
			[control](const EmptyArgs&) { return control->Observe(); }, observe);

		registry.Register<EmptyArgs, StateReply>(
			"pause", "Pause the game without consuming remaining input frames. Cancels an active step.",
			[control](const EmptyArgs&) { return control->Pause(); }, mutation);

		registry.Register<EmptyArgs, StateReply>(
			"resume", "Run continuously with previously scheduled input. Busy during a step.",
			[control](const EmptyArgs&) { return control->Resume(); }, mutation);

		registry.Register<SendInputArgs, OperationIdsReply>("send_input",
			"Only tool for buttons and sticks. Atomically schedule independent frame-duration actions; returns one operation ID per action. On pause, input starts before the first frame of the next step. Actions may overlap; steps within an action run sequentially.",
			[control](const SendInputArgs& args) { return control->SendInput(args); });

		registry.Register<StepArgs, OperationIdReply>("step",
			"From pause, run exactly frames emulated frames and pause again. Uses input already scheduled with send_input; always captures the final PNG. Returns an operation ID; retrieve the image with get_operation.",
			[control](const StepArgs& args) { return control->StepFrames(args); });

		registry.Register<IdArgs, ToolReply<OperationInfo>>(
			"get_operation",
			"Nonblocking lookup of an operation ID. A completed step includes the final PNG image; queued/running means check again.",
			[control](const IdArgs& args) { return control->GetOperation(args); }, readWorker);

		registry.Register<IdArgs, OperationInfo>("cancel_operation",
			"Cancel one input action, queued VM operation, or active step. Started file/VM operations cannot be rolled back.",
			[control](const IdArgs& args) { return control->CancelOperation(args); });

		registry.Register<ControllerArgs, CancelledReply>("cancel_all_inputs",
			"Release all MCP input, or only input for the specified controller.",
			[control](const ControllerArgs& args) { return control->CancelAllInputs(args); });

		registry.Register<BootArgs, OperationIdReply>("boot",
			"Boot an absolute game or ELF path when no VM is active; returns an operation ID.",
			[control](const BootArgs& args) { return control->Boot(args); });

		registry.Register<RequestArgs, OperationIdReply>("reset",
			"Reset the VM and cancel old inputs; returns an operation ID.",
			[control](const RequestArgs& args) { return control->Reset(args); });

		registry.Register<StopArgs, OperationIdReply>("stop",
			"Stop the VM and cancel old inputs; returns an operation ID.",
			[control](const StopArgs& args) { return control->StopVm(args); });

		registry.Register<DiscArgs, OperationIdReply>("change_disc",
			"Change disc to an absolute path; returns an operation ID.",
			[control](const DiscArgs& args) { return control->ChangeDisc(args); });

		registry.Register<RequestArgs, OperationIdReply>("eject_disc", "Eject the disc; returns an operation ID.",
			[control](const RequestArgs& args) { return control->EjectDisc(args); });

		registry.Register<SpeedArgs, OperationIdReply>("set_speed",
			"Set a temporary multiplier 0.1..10 or unlimited=true; returns an operation ID.",
			[control](const SpeedArgs& args) { return control->SetSpeed(args); });

		registry.Register<EmptyArgs, SaveStatesReply>(
			"list_save_states", "Immediately list save slots of the current game.",
			[control](const EmptyArgs&) { return control->ListSaveStates(); }, readCpu);

		registry.Register<SaveArgs, OperationIdReply>("save_state",
			"Save to slot 1..10 or absolute path; existing saves require overwrite=true. Returns an operation ID.",
			[control](const SaveArgs& args) { return control->SaveState(args); });

		registry.Register<LoadArgs, OperationIdReply>("load_state",
			"Load slot 1..10 or absolute path and cancel old inputs. Returns an operation ID.",
			[control](const LoadArgs& args) { return control->LoadState(args); });
	}
} // namespace Mcp
