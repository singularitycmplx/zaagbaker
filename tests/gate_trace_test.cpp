#include <cmath>
#include <memory>

#include "rack/chain.h"

int main() {
  using namespace zaagbaker;
  auto live = std::make_unique<ui::LiveState>();
  auto chain = std::make_unique<rack::Chain>();
  chain->set_gate_traces(live->gate_trace);
  chain->set_rate(48000);
  auto patch = std::make_unique<ui::Patch>();
  auto gate = ui::make_module(ui::ModuleType::Gate, 42);
  gate.enabled = true;
  gate.p[0] = -12;
  gate.p[1] = 1; gate.p[2] = 0; gate.p[3] = 5;
  ui::insert_module(patch->rack, gate, 0);
  chain->load(*patch);
  double left = 0, right = 0;
  for (int i = 0; i < 4800; ++i) chain->process(0.5, left, right);
  ui::GateTrace::Point points[ui::GateTrace::kPoints];
  live->gate_trace[0].latest(points);
  auto open = points[ui::GateTrace::kPoints - 1];
  if (open.uid != 42 || open.high < 0.49f || open.input < 0.49f || open.output < 0.45f || open.gain < 0.9f)
    return 1;
  for (int i = 0; i < 9600; ++i) chain->process(0.01, left, right);
  live->gate_trace[0].latest(points);
  auto closed = points[ui::GateTrace::kPoints - 1];
  if (closed.uid != 42 || closed.input < 0.009f || closed.output > 0.001f || closed.gain > 0.1f) return 2;
  return 0;
}
