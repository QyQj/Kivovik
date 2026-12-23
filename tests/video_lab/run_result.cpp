import kivovik.tests;
import video_lab.run_result;

namespace kivovik::tests {
void checkVideoLabResult()
{
    lab::RunResult timed{true};
    require(timed.exitCode(0) == 2, "Implicit timed window exit is cancellation");
    timed.observe("COMPLETE");
    timed.observe("READY adapter");
    require(timed.childExit(true, 0) == 1, "READY alone cannot complete a timed loopback");
    require(timed.childExit(true, 2) == 2, "Propagate receiver cancellation");
    timed.observe("COMPLETE");
    require(timed.childExit(false, 0) == 1 && timed.childExit(true, 1) == 1, "Reject failed receiver exits");
    require(timed.childExit(true, 0) == 0, "Accept explicit timed completion and clean exit");
    timed.close();
    require(timed.finish(0) == 2 && timed.exitCode(0) == 2, "Window close wins over late completion");

    lab::RunResult success{true};
    success.finish(0);
    success.close();
    require(success.exitCode(0) == 0, "Preserve completed result during teardown");

    lab::RunResult manual{false};
    manual.observe("READY adapter");
    manual.close();
    require(manual.childExit(true, 0) == 0 && manual.exitCode(0) == 0, "Manual runs still end normally");
}
}
