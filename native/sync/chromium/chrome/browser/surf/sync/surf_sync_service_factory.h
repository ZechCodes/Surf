// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#ifndef CHROME_BROWSER_SURF_SYNC_SURF_SYNC_SERVICE_FACTORY_H_
#define CHROME_BROWSER_SURF_SYNC_SURF_SYNC_SERVICE_FACTORY_H_

#include "base/no_destructor.h"
#include "chrome/browser/profiles/profile_keyed_service_factory.h"

class Profile;

namespace surf {

class SurfSyncService;

// Regular profiles only; created with the profile so scheduling starts at
// browser startup. Null while testing: unit tests never spawn the helper.
class SurfSyncServiceFactory : public ProfileKeyedServiceFactory {
 public:
  static SurfSyncService* GetForProfile(Profile* profile);
  static SurfSyncServiceFactory* GetInstance();

  SurfSyncServiceFactory(const SurfSyncServiceFactory&) = delete;
  SurfSyncServiceFactory& operator=(const SurfSyncServiceFactory&) = delete;

 private:
  friend base::NoDestructor<SurfSyncServiceFactory>;
  SurfSyncServiceFactory();
  ~SurfSyncServiceFactory() override;

  std::unique_ptr<KeyedService> BuildServiceInstanceForBrowserContext(
      content::BrowserContext* context) const override;
  bool ServiceIsCreatedWithBrowserContext() const override;
  bool ServiceIsNULLWhileTesting() const override;
};

}  // namespace surf

#endif  // CHROME_BROWSER_SURF_SYNC_SURF_SYNC_SERVICE_FACTORY_H_
