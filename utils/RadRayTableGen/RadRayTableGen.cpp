// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#include "RadRayTableGen.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/TableGen/Main.h"
#include "llvm/TableGen/Record.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MSFileSystem.h"
#include <memory>

using namespace llvm;

namespace {
enum Action { Records, Visitors, Internal, Documentation };
cl::opt<bool> Help("help", cl::desc("Display available options"));
cl::opt<Action> Generate(
    cl::desc("RadRay metadata output"), cl::init(Records),
    cl::values(clEnumValN(Records, "gen-radray-records", "Public wire records"),
               clEnumValN(Visitors, "gen-radray-visitors", "Public visitors"),
               clEnumValN(Internal, "gen-radray-internal", "Compiler storage"),
               clEnumValN(Documentation, "gen-radray-doc",
                          "SDK record reference"),
               clEnumValEnd));

bool run(raw_ostream &out, RecordKeeper &records) {
  const auto schema = radray_tblgen::readSchema(records);
  switch (Generate) {
  case Records:
    emitRecords(schema, out);
    break;
  case Visitors:
    emitVisitors(schema, out);
    break;
  case Internal:
    emitInternal(schema, out);
    break;
  case Documentation:
    emitDocumentation(schema, out);
    break;
  }
  return false;
}
} // namespace

int main(int argc, char **argv) {
  // This fork routes TableGen input and output through a per-thread filesystem.
  if (sys::fs::SetupPerThreadFileSystem())
    return 1;
  sys::fs::AutoCleanupPerThreadFileSystem cleanup;
  sys::fs::MSFileSystem *disk = nullptr;
  if (FAILED(CreateMSFileSystemForDisk(&disk)))
    return 1;
  std::unique_ptr<sys::fs::MSFileSystem> fs(disk);
  sys::fs::AutoPerThreadSystem thread(fs.get());
  cl::ParseCommandLineOptions(argc, argv, "RadRay metadata generator");
  if (Help) {
    cl::PrintHelpMessage();
    return 0;
  }
  return TableGenMain(argv[0], &run);
}
