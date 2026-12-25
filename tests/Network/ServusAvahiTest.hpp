#pragma once
#include <servus/servus.h>
// Catch2 has one too
#undef WARN

#include <memory>

//! Made and destroyed by the code of another file
std::unique_ptr<servus::avahi::Servus> announceElsewhere(int port);
void destroyElsewhere(std::unique_ptr<servus::avahi::Servus>);
