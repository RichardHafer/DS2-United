// Dead Space 2 United by Richard Hafer.
#pragma once
#include "generated_versus_objectives.h"
#include <cstdio>
namespace coop { namespace objective_native {
bool Install(FILE* log);
bool Installed();
void WriteDiagnostics(FILE* log);
bool CatalogReady(unsigned map);
void SetMap(unsigned map);
void Reset();
bool ValidateIntent(unsigned machine, coop_versus_objectives::Command& command, const char*& reason);
bool Project(const coop_versus_objectives::Item& before, const coop_versus_objectives::Item& after,
             coop_versus_objectives::Key lock, uint64_t actor, bool authoritative, const char*& reason);
bool FinalizeConsume(const coop_versus_objectives::Item& consumed, coop_versus_objectives::Key lock,
                     uint64_t actor, const char*& reason);
} }
