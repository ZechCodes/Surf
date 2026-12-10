// Copyright 2026 Surf. SPDX-License-Identifier: BSD-3-Clause
#include "store.h"

#include <charconv>
#include <memory>
#include <utility>

namespace surf::history {
namespace {
// SQLite obtains its PRNG seed from the OS VFS. Set RFC 4122 version/variant.
constexpr char kUuid[] =
    "lower(hex(randomblob(4)))||'-'||lower(hex(randomblob(2)))||'-4'||"
    "substr(lower(hex(randomblob(2))),2)||'-'||"
    "substr('89ab',abs(random()%4)+1,1)||substr(lower(hex(randomblob(2))),2)||"
    "'-'||lower(hex(randomblob(6)))";
int64_t Number(const std::string& s) {
  int64_t n = -1;
  const char* last = std::to_address(s.end());
  auto [end, error] = std::from_chars(s.data(), last, n);
  return error == std::errc() && end == last ? n : -1;
}
Record Decode(const Row& r) {
  Record v;
  v.entity = r[0];
  v.navigation = r[1];
  v.url = r[2];
  v.title = r[3];
  v.time = r[4];
  v.transition = r[5];
  v.redirects = r[6];
  v.payload = r[7];
  v.device = r[8];
  v.revision = Number(r[9]);
  return v;
}
constexpr char kRecordColumns[] =
    "entity,navigation,url,title,time,transition,redirects,payload,device,"
    "revision";
}  // namespace
Store::Store(Database& db, Projection& projection)
    : db_(db), projection_(projection) {}
bool Store::Exec(const std::string& sql, const Row& args) {
  return db_.get().Execute(sql, args);
}
bool Store::Query(const std::string& sql, const Row& args, Rows* rows) {
  return db_.get().Query(sql, args, rows);
}
bool Store::Atomic(const std::function<bool()>& body) {
  if (!Exec("SAVEPOINT surf_history"))
    return false;
  if (!body()) {
    healthy_ = Exec("ROLLBACK TO surf_history") && healthy_;
    healthy_ = Exec("RELEASE surf_history") && healthy_;
    return false;
  }
  if (Exec("RELEASE surf_history"))
    return true;
  healthy_ = false;
  return false;
}
bool Store::Meta(const std::string& key, std::string* value) {
  Rows rows;
  if (!Query("SELECT value FROM surf_history_meta WHERE key=?", {key}, &rows) ||
      rows.size() != 1)
    return false;
  *value = rows[0][0];
  return true;
}
bool Store::Put(const std::string& key, const std::string& value) {
  return Exec("INSERT OR REPLACE INTO surf_history_meta VALUES(?,?)",
              {key, value});
}
bool Store::Initialize() {
  return Atomic([&] {
    if (!Exec("CREATE TABLE IF NOT EXISTS surf_history_meta(key TEXT PRIMARY "
              "KEY,value TEXT NOT NULL)"))
      return false;
    if (!Exec("INSERT OR IGNORE INTO surf_history_meta "
              "VALUES('schema','1'),('enabled','0'),('generation','1'),('"
              "account',''),('stream',''),('device',''),('fence',''),('"
              "suppress','0'),('clear_pending','0'),('cursor','0')"))
      return false;
    if (!Exec(
            "INSERT OR IGNORE INTO surf_history_meta SELECT 'profile_device'," +
            std::string(kUuid)))
      return false;
    std::string schema;
    if (!Meta("schema", &schema) || (schema != "1" && schema != "2"))
      return false;  // Never downgrade.
    if (!Exec("CREATE TABLE IF NOT EXISTS surf_history_visits("
              "entity TEXT PRIMARY KEY,local_visit INTEGER UNIQUE,navigation "
              "TEXT NOT NULL,capture_key TEXT UNIQUE,"
              "url TEXT NOT NULL,title TEXT NOT NULL,time TEXT NOT "
              "NULL,transition TEXT NOT NULL,"
              "redirects TEXT NOT NULL,payload TEXT NOT NULL,device TEXT NOT "
              "NULL,revision INTEGER NOT NULL DEFAULT 0,"
              "generation INTEGER NOT NULL,eligibility TEXT NOT NULL,origin "
              "TEXT NOT NULL)"))
      return false;
    if (!Exec("CREATE TABLE IF NOT EXISTS surf_history_outbox("
              "op TEXT PRIMARY KEY,kind TEXT NOT NULL,entity TEXT NOT "
              "NULL,generation INTEGER NOT NULL,"
              "payload TEXT NOT NULL,base_seq INTEGER NOT NULL,account TEXT "
              "NOT NULL,stream TEXT NOT NULL,"
              "device TEXT NOT NULL,fence TEXT NOT NULL,wire BLOB,state TEXT "
              "NOT NULL DEFAULT 'pending')"))
      return false;
    if (!Exec("CREATE INDEX IF NOT EXISTS surf_history_outbox_entity ON "
              "surf_history_outbox(entity)"))
      return false;
    if (!Exec("CREATE TABLE IF NOT EXISTS surf_history_deleted(entity TEXT "
              "PRIMARY KEY)"))
      return false;
    if (!Exec("CREATE TABLE IF NOT EXISTS surf_history_desired(entity TEXT "
              "PRIMARY KEY,title TEXT NOT NULL,payload TEXT NOT NULL)"))
      return false;
    if (!Exec("CREATE TABLE IF NOT EXISTS surf_history_confirmed(entity TEXT "
              "PRIMARY KEY,title TEXT NOT NULL,payload TEXT NOT NULL,revision "
              "INTEGER NOT NULL)"))
      return false;
    if (schema == "1") {
      // Preserve pending local desired state when upgrading the first
      // candidate.
      if (!Exec("INSERT OR IGNORE INTO surf_history_desired SELECT "
                "entity,title,payload FROM surf_history_visits WHERE "
                "eligibility='sync' AND entity IN (SELECT entity FROM "
                "surf_history_outbox WHERE kind IN ('create','replace') AND "
                "state IN ('pending','ready'))") ||
          !Put("schema", "2"))
        return false;
    }
    // Deletion trigger is the atomic adapter boundary for ALL upstream deletion
    // paths, including date/URL selections. It survives transaction rollback.
    const std::string trigger =
        "CREATE TRIGGER IF NOT EXISTS surf_history_delete BEFORE DELETE ON "
        "visits BEGIN "
        "INSERT INTO "
        "surf_history_outbox(op,kind,entity,generation,payload,base_seq,"
        "account,stream,device,fence) SELECT " +
        std::string(kUuid) +
        ", 'delete',entity,generation,'',0,"
        "(SELECT value FROM surf_history_meta WHERE key='account'),"
        "(SELECT value FROM surf_history_meta WHERE key='stream'),"
        "(SELECT value FROM surf_history_meta WHERE key='device'),"
        "(SELECT value FROM surf_history_meta WHERE key='fence') "
        "FROM surf_history_visits WHERE local_visit=OLD.id AND eligibility IN "
        "('sync','remote') "
        "AND entity NOT IN (SELECT entity FROM surf_history_deleted) "
        "AND (SELECT value FROM surf_history_meta WHERE key='suppress')='0';"
        "INSERT OR IGNORE INTO surf_history_deleted SELECT entity FROM "
        "surf_history_visits WHERE local_visit=OLD.id "
        "AND (SELECT value FROM surf_history_meta WHERE key='suppress')='0';"
        "UPDATE surf_history_outbox SET state='held',payload='' WHERE kind IN "
        "('create','replace') AND entity IN "
        "(SELECT entity FROM surf_history_visits WHERE local_visit=OLD.id);"
        "DELETE FROM surf_history_confirmed WHERE entity IN "
        "(SELECT entity FROM surf_history_visits WHERE local_visit=OLD.id);"
        "DELETE FROM surf_history_desired WHERE entity IN "
        "(SELECT entity FROM surf_history_visits WHERE local_visit=OLD.id);"
        "UPDATE surf_history_visits SET url='',title='',time='',transition='',"
        "redirects='',payload='' WHERE local_visit=OLD.id AND "
        "eligibility!='quarantine';"
        "UPDATE surf_history_visits SET local_visit=NULL,eligibility=CASE WHEN "
        "eligibility='quarantine' THEN eligibility ELSE 'deleted' END "
        "WHERE local_visit=OLD.id; END";
    return Exec("DROP TRIGGER IF EXISTS surf_history_delete") &&
           Exec(trigger) && Reconcile();
  });
}
bool Store::SetAuthority(const Authority& a) {
  const int64_t fence = Number(a.fence);
  if (a.generation < 1 || fence < 1 || fence > 9007199254740991LL ||
      a.fence != std::to_string(fence) ||
      (a.enabled &&
       (a.account.empty() || a.stream.empty() || a.device.empty())))
    return false;
  return Atomic([&] {
    std::string account, stream, device, generation, old_fence;
    if (!Meta("account", &account) || !Meta("stream", &stream) ||
        !Meta("device", &device) || !Meta("fence", &old_fence) ||
        (!old_fence.empty() &&
         (Number(old_fence) < 1 ||
          old_fence != std::to_string(Number(old_fence)) ||
          Number(old_fence) > 9007199254740991LL)) ||
        fence < Number(old_fence) || !Meta("generation", &generation))
      return false;
    // Account replacement requires explicit separate profile/rebinding policy.
    // Never relabel an old account's records or bytes.
    if ((!account.empty() && account != a.account) ||
        (!stream.empty() && stream != a.stream) ||
        (!device.empty() && device != a.device) ||
        a.generation < Number(generation))
      return false;
    if (a.generation != Number(generation))
      return false;  // LearnClear first.
    return Put("account", a.account) && Put("stream", a.stream) &&
           Put("device", a.device) && Put("fence", a.fence) &&
           Put("enabled", a.enabled ? "1" : "0");
  });
}
bool Store::Queue(const std::string& kind,
                  const std::string& entity,
                  const std::string& payload,
                  const std::string& base_seq) {
  return Exec(
      "INSERT INTO "
      "surf_history_outbox(op,kind,entity,generation,payload,base_seq,account,"
      "stream,device,fence) SELECT " +
          std::string(kUuid) +
          ",?,?,CAST((SELECT value FROM surf_history_meta WHERE "
          "key='generation') AS INTEGER),?,?,"
          "(SELECT value FROM surf_history_meta WHERE key='account'),(SELECT "
          "value FROM surf_history_meta WHERE key='stream'),"
          "(SELECT value FROM surf_history_meta WHERE key='device'),(SELECT "
          "value FROM surf_history_meta WHERE key='fence')",
      {kind, entity, payload, base_seq});
}
bool Store::HasNavigation(const std::string& navigation, bool* found) {
  Rows rows;
  if (!Query("SELECT 1 FROM surf_history_visits WHERE capture_key=?",
             {navigation}, &rows))
    return false;
  *found = !rows.empty();
  return true;
}
bool Store::Capture(int64_t visit, const std::string& navigation, Record r) {
  if (visit <= 0 || navigation.empty())
    return false;
  return Atomic([&] {
    bool found;
    if (!HasNavigation(navigation, &found))
      return false;
    if (found)
      return true;
    std::string enabled, generation, clear, device;
    if (!Meta("enabled", &enabled) || !Meta("generation", &generation) ||
        !Meta("clear_pending", &clear) || !Meta("device", &device))
      return false;
    if (device.empty() && !Meta("profile_device", &device))
      return false;
    const std::string eligibility =
        enabled == "1" && clear == "0" ? "sync" : "local";
    // Adapter minted the independent UUID and serialized the same entity into
    // payload.
    if (r.entity.rfind(generation + ":", 0) != 0)
      return false;
    if (!Exec("INSERT INTO surf_history_visits "
              "VALUES(?,?,?,?,?,?,?,?,?,?,?,0,?,?, 'local')",
              {r.entity, std::to_string(visit), r.navigation, navigation, r.url,
               r.title, r.time, r.transition, r.redirects, r.payload, device,
               generation, eligibility}))
      return false;
    return eligibility != "sync" || Queue("create", r.entity, r.payload, "0");
  });
}
bool Store::GetRecord(int64_t visit, Record* record) {
  Rows rows;
  if (!Query(std::string("SELECT ") + kRecordColumns +
                 " FROM surf_history_visits WHERE local_visit=?",
             {std::to_string(visit)}, &rows) ||
      rows.size() != 1)
    return false;
  *record = Decode(rows[0]);
  return true;
}
bool Store::UpdateTitle(int64_t visit,
                        const std::string& title,
                        const std::string& payload) {
  return Atomic([&] {
    Rows rows;
    if (!Query("SELECT entity,revision,eligibility FROM surf_history_visits "
               "WHERE local_visit=?",
               {std::to_string(visit)}, &rows))
      return false;
    if (rows.empty())
      return true;
    if (!Exec("UPDATE surf_history_visits SET title=?,payload=? WHERE "
              "local_visit=?",
              {title, payload, std::to_string(visit)}))
      return false;
    // One immutable create stays intact. A later title becomes a CAS
    // replacement only once its predecessor was acknowledged; coalesce unsent
    // title intents.
    if (rows[0][2] != "sync")
      return true;
    // Desired title survives pulls of an earlier immutable local operation.
    if (!Exec("INSERT OR REPLACE INTO surf_history_desired VALUES(?,?,?)",
              {rows[0][0], title, payload}))
      return false;
    Rows pending;
    if (!Query("SELECT 1 FROM surf_history_outbox WHERE entity=? AND state IN "
               "('pending','ready')",
               {rows[0][0]}, &pending))
      return false;
    return !pending.empty() ||
           Queue("replace", rows[0][0], payload, rows[0][1]);
  });
}
bool Store::ReadIntents(const std::string& predicate,
                        std::vector<Intent>* out) {
  Rows rows;
  out->clear();
  if (!Query("SELECT op,kind,entity,CAST(generation AS "
             "TEXT),payload,CAST(base_seq AS "
             "TEXT),account,stream,device,fence,COALESCE(wire,'') FROM "
             "surf_history_outbox WHERE " +
                 predicate + " ORDER BY rowid LIMIT 100",
             {}, &rows))
    return false;
  for (const auto& r : rows)
    out->push_back(
        {r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10]});
  return true;
}
bool Store::Pending(std::vector<Intent>* intents) {
  return ReadIntents(
      "state='pending' AND (SELECT value FROM surf_history_meta WHERE "
      "key='enabled')='1' AND fence=(SELECT value FROM surf_history_meta WHERE "
      "key='fence')",
      intents);
}
bool Store::Seal(const Intent& i, const std::string& wire) {
  if (wire.empty() || wire.size() > 65536)
    return false;
  return Atomic([&] {
    Rows rows;
    if (!Query(
            "SELECT op,kind,entity,CAST(generation AS "
            "TEXT),payload,CAST(base_seq AS "
            "TEXT),account,stream,device,fence,COALESCE(wire,'') FROM "
            "surf_history_outbox WHERE op=? AND state='pending' AND "
            "fence=(SELECT value FROM surf_history_meta WHERE key='fence') AND "
            "(SELECT value FROM surf_history_meta WHERE key='enabled')='1'",
            {i.op}, &rows))
      return false;
    if (rows.size() != 1 ||
        rows[0] != Row{i.op, i.kind, i.entity, i.generation, i.payload,
                       i.base_seq, i.account, i.stream, i.device, i.fence, ""})
      return false;
    return Exec(
        "UPDATE surf_history_outbox SET wire=CAST(? AS BLOB),state='ready' "
        "WHERE op=?",
        {wire, i.op});
  });
}
bool Store::Uploadable(std::vector<Intent>* intents) {
  return ReadIntents(
      "state='ready' AND generation=CAST((SELECT value FROM surf_history_meta "
      "WHERE key='generation') AS INTEGER) AND account=(SELECT value FROM "
      "surf_history_meta WHERE key='account') AND stream=(SELECT value FROM "
      "surf_history_meta WHERE key='stream') AND (SELECT value FROM "
      "surf_history_meta WHERE key='enabled')='1' AND ((SELECT value FROM "
      "surf_history_meta WHERE key='clear_pending')='0' OR kind='clear')",
      intents);
}
bool Store::Acknowledge(const std::string& op,
                        const std::string& status,
                        int64_t revision) {
  if (status != "accepted" && status != "duplicate" &&
      status != "already_deleted")
    return false;
  if (revision < 0)
    return false;
  return Atomic([&] {
    Rows rows;
    if (!Query("SELECT kind,entity,payload,generation FROM surf_history_outbox "
               "WHERE op=? "
               "AND wire IS NOT NULL",
               {op}, &rows))
      return false;
    if (rows.empty())
      return true;
    if (rows[0][0] == "clear")
      return false;  // Require authoritative new-generation LearnClear.
    // A delayed receipt can resolve an ambiguous old create after a clear.
    // An explicitly recovered `never` record remains the user's local copy.
    std::string generation;
    if (!Meta("generation", &generation))
      return false;
    if (rows[0][0] == "create" && Number(rows[0][3]) < Number(generation)) {
      Rows quarantined;
      if (!Query("SELECT 1 FROM surf_history_visits WHERE entity=? AND "
                 "eligibility='quarantine'",
                 {rows[0][1]}, &quarantined))
        return false;
      if (!quarantined.empty() && !Barrier(rows[0][1]))
        return false;
    }
    if (status == "already_deleted" || rows[0][0] == "delete") {
      if (!Barrier(rows[0][1]))
        return false;
    } else {
      if (!Exec("UPDATE surf_history_visits SET revision=MAX(revision,?) WHERE "
                "entity=?",
                {std::to_string(revision), rows[0][1]}))
        return false;
    }
    if (!Exec("DELETE FROM surf_history_desired WHERE entity=? AND payload=?",
              {rows[0][1], rows[0][2]}))
      return false;
    // Once the latest local intent is acknowledged, a known later server
    // revision wins. Retain its payload while local desired state was visible.
    Rows confirmed;
    if (!Query(
            "SELECT c.title,c.payload,c.revision,v.local_visit FROM "
            "surf_history_confirmed c JOIN surf_history_visits v USING(entity) "
            "WHERE c.entity=? AND c.revision>? AND v.local_visit IS NOT NULL "
            "AND NOT EXISTS (SELECT 1 FROM surf_history_desired d WHERE "
            "d.entity=c.entity)",
            {rows[0][1], std::to_string(revision)}, &confirmed))
      return false;
    if (!confirmed.empty()) {
      const auto& latest = confirmed[0];
      if (!projection_.get().SetTitle(Number(latest[3]), latest[0]) ||
          !Exec("UPDATE surf_history_visits SET title=?,payload=?,revision=? "
                "WHERE entity=?",
                {latest[0], latest[1], latest[2], rows[0][1]}))
        return false;
    }
    if (!Exec(
            "DELETE FROM surf_history_confirmed WHERE entity=? AND NOT EXISTS "
            "(SELECT 1 FROM surf_history_desired WHERE entity=?)",
            {rows[0][1], rows[0][1]}))
      return false;
    if (!Exec("DELETE FROM surf_history_outbox WHERE op=?", {op}))
      return false;
    Rows record;
    if (!Query(
            "SELECT payload,revision FROM surf_history_visits WHERE entity=? "
            "AND eligibility='sync' AND local_visit IS NOT NULL AND payload!=? "
            "AND entity NOT IN (SELECT entity FROM surf_history_deleted) "
            "AND entity IN (SELECT entity FROM surf_history_desired)",
            {rows[0][1], rows[0][2]}, &record))
      return false;
    return record.empty() ||
           Queue("replace", rows[0][1], record[0][0], record[0][1]);
  });
}
bool Store::Allowed(const Authority& a) {
  std::string enabled, account, stream, device, fence, generation;
  return Meta("enabled", &enabled) && Meta("account", &account) &&
         Meta("stream", &stream) && Meta("device", &device) &&
         Meta("fence", &fence) && Meta("generation", &generation) &&
         a.enabled && enabled == "1" && a.account == account &&
         a.stream == stream && a.device == device && a.fence == fence &&
         a.generation == Number(generation);
}
bool Store::Barrier(const std::string& entity) {
  if (!Exec("INSERT OR IGNORE INTO surf_history_deleted VALUES(?)", {entity}))
    return false;
  Rows rows;
  if (!Query("SELECT local_visit FROM surf_history_visits WHERE entity=? AND "
             "local_visit IN (SELECT id FROM visits)",
             {entity}, &rows))
    return false;
  std::vector<int64_t> ids;
  for (const auto& r : rows)
    ids.push_back(Number(r[0]));
  if (!projection_.get().Remove(ids))
    return false;
  return Exec("DELETE FROM surf_history_confirmed WHERE entity=?", {entity}) &&
         Exec("DELETE FROM surf_history_desired WHERE entity=?", {entity}) &&
         Exec(
             "UPDATE surf_history_outbox SET state='held',payload='' WHERE "
             "entity=? AND "
             "kind IN ('create','replace')",
             {entity}) &&
         Exec(
             "UPDATE surf_history_visits SET "
             "local_visit=NULL,eligibility='deleted',payload='',url='',title=''"
             ",redirects='',time='',transition='' WHERE entity=?",
             {entity});
}
bool Store::LearnDelete(const Authority& a, const std::string& entity) {
  return Atomic([&] { return Allowed(a) && Barrier(entity); });
}
bool Store::ApplyRemote(const Authority& a, const Record& r) {
  if (r.revision <= 0 ||
      r.entity.rfind(std::to_string(a.generation) + ":", 0) != 0)
    return false;
  return Atomic([&] {
    if (!Allowed(a))
      return false;
    std::string clear;
    if (!Meta("clear_pending", &clear) || clear != "0")
      return false;
    Rows deleted;
    if (!Query("SELECT 1 FROM surf_history_deleted WHERE entity=?", {r.entity},
               &deleted))
      return false;
    if (!deleted.empty())
      return true;  // Delayed checkpoint cannot resurrect.
    Rows existing;
    if (!Query(std::string("SELECT ") + kRecordColumns +
                   ",local_visit,eligibility FROM surf_history_visits WHERE "
                   "entity=?",
               {r.entity}, &existing))
      return false;
    if (!existing.empty()) {
      const auto& e = existing[0];
      if (e[11] == "never" || e[11] == "quarantine" || e[11] == "deleted")
        return true;
      if (r.revision <= Number(e[9]))
        return true;
      // Replacement may change title only. Payload itself retains unknown keys.
      if (r.navigation != e[1] || r.url != e[2] || r.time != e[4] ||
          r.transition != e[5] || r.redirects != e[6])
        return false;
      Rows desired;
      if (!Query("SELECT 1 FROM surf_history_desired WHERE entity=?",
                 {r.entity}, &desired))
        return false;
      if (!desired.empty()) {
        if (!Exec(
                "INSERT OR REPLACE INTO surf_history_confirmed VALUES(?,?,?,?)",
                {r.entity, r.title, r.payload, std::to_string(r.revision)}))
          return false;
        return Exec("UPDATE surf_history_visits SET revision=? WHERE entity=?",
                    {std::to_string(r.revision), r.entity});
      }
      if (!projection_.get().SetTitle(Number(e[10]), r.title))
        return false;
      return Exec("DELETE FROM surf_history_confirmed WHERE entity=?",
                  {r.entity}) &&
             Exec(
                 "UPDATE surf_history_visits SET title=?,payload=?,revision=? "
                 "WHERE "
                 "entity=?",
                 {r.title, r.payload, std::to_string(r.revision), r.entity});
    }
    const int64_t id = projection_.get().Insert(r);
    if (id <= 0)
      return false;
    return Exec(
        "INSERT INTO surf_history_visits VALUES(?,?,?,NULL,?,?,?,?,?,?,?,?,?, "
        "'remote','remote')",
        {r.entity, std::to_string(id), r.navigation, r.url, r.title, r.time,
         r.transition, r.redirects, r.payload, r.device,
         std::to_string(r.revision), std::to_string(a.generation)});
  });
}
bool Store::LearnClear(const Authority& a, int64_t next) {
  if (next <= a.generation)
    return false;
  return Atomic([&] {
    if (!Allowed(a))
      return false;
    if (!Put("suppress", "1"))
      return false;
    Rows rows;
    if (!Query("SELECT local_visit FROM surf_history_visits WHERE eligibility "
               "IN ('sync','remote') AND local_visit IS NOT NULL",
               {}, &rows))
      return false;
    if (!Exec("UPDATE surf_history_visits SET eligibility=CASE WHEN "
              "origin='local' AND revision=0 AND entity IN (SELECT entity FROM "
              "surf_history_outbox WHERE kind='create') "
              "THEN 'quarantine' ELSE 'deleted' END WHERE "
              "eligibility IN ('sync','remote')"))
      return false;
    std::vector<int64_t> ids;
    for (const auto& r : rows)
      ids.push_back(Number(r[0]));
    if (!projection_.get().Remove(ids))
      return false;
    return Exec(
               "UPDATE surf_history_visits SET local_visit=NULL WHERE "
               "eligibility IN ('quarantine','deleted')") &&
           Exec(
               "UPDATE surf_history_outbox SET state='held' WHERE generation<?",
               {std::to_string(next)}) &&
           Put("generation", std::to_string(next)) && Put("suppress", "0") &&
           Put("clear_pending", "0");
  });
}
bool Store::QueueClear(const Authority& a) {
  return Atomic([&] {
    if (!Allowed(a))
      return false;
    std::string pending;
    if (!Meta("clear_pending", &pending))
      return false;
    if (pending == "1")
      return true;
    if (!Queue("clear", "", "", "0") || !Put("clear_pending", "1"))
      return false;
    Rows rows;
    if (!Query("SELECT entity FROM surf_history_visits WHERE eligibility IN "
               "('sync','remote')",
               {}, &rows))
      return false;
    for (const auto& r : rows)
      if (!Barrier(r[0]))
        return false;
    return true;
  });
}
bool Store::Cursor(int64_t* cursor) {
  std::string value;
  if (!Meta("cursor", &value))
    return false;
  *cursor = Number(value);
  return *cursor >= 0;
}
bool Store::AdvanceCursor(const Authority& authority,
                          int64_t expected,
                          int64_t next) {
  if (expected < 0 || next < expected)
    return false;
  return Atomic([&] {
    int64_t cursor;
    return Allowed(authority) && Cursor(&cursor) && cursor == expected &&
           Put("cursor", std::to_string(next));
  });
}
bool Store::RecoverLocalOnly(const std::string& entity) {
  return Atomic([&] {
    Rows rows;
    if (!Query(std::string("SELECT ") + kRecordColumns +
                   " FROM surf_history_visits WHERE entity=? AND "
                   "eligibility='quarantine'",
               {entity}, &rows) ||
        rows.size() != 1)
      return false;
    const int64_t id = projection_.get().Insert(Decode(rows[0]));
    return id > 0 && Exec(
                         "UPDATE surf_history_visits SET "
                         "local_visit=?,eligibility='never' WHERE entity=?",
                         {std::to_string(id), entity});
  });
}
bool Store::BeforeLocalClear() {
  // Run the same trigger as all other explicit deletes before upstream drops
  // visits. Local clear enumerates KNOWN IDs; it is not global synced clear.
  return Atomic([&] {
    if (!Exec("DELETE FROM visits"))
      return false;
    Rows hidden;
    if (!Query("SELECT entity FROM surf_history_visits WHERE "
               "eligibility='quarantine'",
               {}, &hidden))
      return false;
    for (const auto& row : hidden)
      if (!Barrier(row[0]))
        return false;
    return true;
  });
}
bool Store::Reconcile() {
  // A missing upstream row never becomes a new visit or upload. Its identity
  // remains a permanent guard. This also handles an older browser deleting
  // rows.
  Rows rows;
  if (!Query("SELECT entity FROM surf_history_visits WHERE local_visit IS NOT "
             "NULL AND local_visit NOT IN (SELECT id FROM visits)",
             {}, &rows))
    return false;
  for (const auto& r : rows) {
    Rows eligible;
    if (!Query("SELECT 1 FROM surf_history_visits WHERE entity=? AND "
               "eligibility IN ('sync','remote') AND entity NOT IN (SELECT "
               "entity FROM surf_history_deleted)",
               {r[0]}, &eligible))
      return false;
    if (!eligible.empty() && !Queue("delete", r[0], "", "0"))
      return false;
    if (!Barrier(r[0]))
      return false;
  }
  return true;
}
}  // namespace surf::history
