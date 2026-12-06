#pragma once

#include "MachineProfile.hpp"
#include <vector>

// Registered machine profiles (CAM-ARCHITECTURE.md §A.3.4), persisted via
// QSettings — same singleton + load-in-constructor shape as
// io/RecentFilesManager.hpp. App-level state, not per-document, so
// NewDocumentDialog and the future Machine/Connection panel share one
// instance.
class MachineStore {
public:
    static MachineStore& instance();

    const std::vector<MachineProfile>& profiles() const { return m_profiles; }
    const MachineProfile* profileById(MachineId id) const;

    // Allocates an id here when `profile.id` is kInvalidMachineId; returns
    // the profile's (possibly newly allocated) id either way.
    MachineId addProfile(MachineProfile profile);
    void updateProfile(const MachineProfile& profile);
    void removeProfile(MachineId id);

private:
    MachineStore();
    void load();
    void save() const;
    MachineId allocateId() { return ++m_lastId; }

    std::vector<MachineProfile> m_profiles;
    MachineId m_lastId = 0;
};
