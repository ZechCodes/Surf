// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "chrome/browser/surf/sync/surf_sync_service_factory.h"

#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/surf/sync/surf_sync_service.h"
#include "components/keyed_service/core/service_access_type.h"

namespace surf {

// static
SurfSyncService* SurfSyncServiceFactory::GetForProfile(Profile* profile) {
  return static_cast<SurfSyncService*>(
      GetInstance()->GetServiceForBrowserContext(profile, /*create=*/true));
}

// static
SurfSyncServiceFactory* SurfSyncServiceFactory::GetInstance() {
  static base::NoDestructor<SurfSyncServiceFactory> instance;
  return instance.get();
}

SurfSyncServiceFactory::SurfSyncServiceFactory()
    : ProfileKeyedServiceFactory("SurfSyncService",
                                 ProfileSelections::BuildForRegularProfile()) {
  DependsOn(HistoryServiceFactory::GetInstance());
}

SurfSyncServiceFactory::~SurfSyncServiceFactory() = default;

std::unique_ptr<KeyedService>
SurfSyncServiceFactory::BuildServiceInstanceForBrowserContext(
    content::BrowserContext* context) const {
  Profile* profile = Profile::FromBrowserContext(context);
  if (!profile || profile->IsOffTheRecord())
    return nullptr;
  history::HistoryService* history = HistoryServiceFactory::GetForProfile(
      profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!history)
    return nullptr;
  return std::make_unique<SurfSyncService>(profile, history);
}

bool SurfSyncServiceFactory::ServiceIsCreatedWithBrowserContext() const {
  return true;
}

bool SurfSyncServiceFactory::ServiceIsNULLWhileTesting() const {
  return true;
}

}  // namespace surf
