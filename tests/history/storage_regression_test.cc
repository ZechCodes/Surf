// Expected-behavior regressions for independent review b9d4606 (F1-F3/F6).
#define main original_storage_main
#include "tests/history/storage_test.cc"
#undef main

void NumericAuthorityRegression() {
  Fixture f;
  f.authority.fence = "10";
  f.Enable();
  f.Capture();
  auto sealed = f.Seal();
  auto stale = f.authority;
  for (const auto& malformed : {"", "0", "-1", "+10", "010", "10x", " 10",
                                "9223372036854775808", "9007199254740992"}) {
    auto bad = f.authority;
    bad.fence = malformed;
    REQUIRE(!f.store->SetAuthority(bad));
    REQUIRE(
        f.db->Scalar("SELECT value FROM surf_history_meta WHERE key='fence'") ==
        "10");
  }
  f.authority.enabled = false;
  f.authority.fence = "11";
  f.Enable();
  f.Restart();
  REQUIRE(!f.store->SetAuthority(stale));
  std::vector<Intent> operations;
  REQUIRE(f.store->Uploadable(&operations) && operations.empty());
  f.authority.enabled = true;
  f.authority.fence = "12";
  f.Enable();
  REQUIRE(f.store->Uploadable(&operations) && operations.size() == 1);
  REQUIRE(operations[0].op == sealed.op);
  REQUIRE(operations[0].wire == std::string("wire\0bytes", 10));
  auto other_device = f.authority;
  other_device.device = "different";
  other_device.fence = "13";
  REQUIRE(!f.store->SetAuthority(other_device));
}
void ClearClassificationRegression() {
  for (int mode = 0; mode != 3; ++mode) {
    Fixture f;
    f.Enable();
    auto id = f.Capture();
    auto op = f.Seal();
    if (mode != 0) {
      REQUIRE(f.store->Acknowledge(op.op, "accepted", 7));
      if (mode == 2)
        REQUIRE(f.store->UpdateTitle(id, "new title", "new payload"));
    }
    REQUIRE(f.store->LearnClear(f.authority, 2));
    f.Restart();
    if (mode == 0) {
      REQUIRE(f.db->Scalar("SELECT wire FROM surf_history_outbox") ==
              std::string("wire\0bytes", 10));
      f.authority.generation = 2;
      f.authority.fence = "2";
      f.Enable();
      REQUIRE(f.store->LearnClear(f.authority, 3));
      f.Restart();
      REQUIRE(f.store->RecoverLocalOnly(f.RecordFor().entity));
      REQUIRE(f.db->Scalar("SELECT eligibility FROM surf_history_visits") ==
              "never");
    } else {
      REQUIRE(!f.store->RecoverLocalOnly(f.RecordFor().entity));
      REQUIRE(
          f.db->Scalar(
                  "SELECT payload||url||title||time FROM surf_history_visits")
              .empty());
      REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_desired") == "0");
    }
  }
}
void LocalClearQuarantineRegression() {
  Fixture f;
  f.Enable();
  f.Capture();
  auto op = f.Seal();
  REQUIRE(f.store->LearnClear(f.authority, 2));
  REQUIRE(f.store->BeforeLocalClear());
  f.Restart();
  REQUIRE(!f.store->RecoverLocalOnly(f.RecordFor().entity));
  REQUIRE(
      f.db->Scalar("SELECT payload||url||title||time FROM surf_history_visits")
          .empty());
  REQUIRE(f.db->Scalar("SELECT wire FROM surf_history_outbox") ==
          std::string("wire\0bytes", 10));
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_deleted") == "1");
  REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_desired") == "0");
}
void TitleOrderingRegression() {
  for (bool pull_first : {false, true}) {
    Fixture f;
    f.Enable();
    auto id = f.Capture();
    auto original = f.RecordFor();
    auto create = f.Seal();
    REQUIRE(f.store->UpdateTitle(id, "B", "payload B"));
    original.revision = 7;
    if (pull_first)
      REQUIRE(f.store->ApplyRemote(f.authority, original));
    REQUIRE(f.store->Acknowledge(create.op, "accepted", 7));
    if (!pull_first)
      REQUIRE(f.store->ApplyRemote(f.authority, original));
    REQUIRE(f.store->ApplyRemote(f.authority, original));
    REQUIRE(f.store->Acknowledge(create.op, "duplicate", 7));
    f.Restart();
    REQUIRE(f.db->Scalar("SELECT title FROM surf_history_visits") == "B");
    REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "1");
    auto replace = f.Seal();
    REQUIRE(replace.kind == "replace" && replace.base_seq == "7");
    REQUIRE(f.store->UpdateTitle(id, "C", "payload C"));
    REQUIRE(f.store->UpdateTitle(id, "D", "payload D"));
    original.title = "B";
    original.payload = "payload B";
    original.revision = 8;
    if (pull_first)
      REQUIRE(f.store->ApplyRemote(f.authority, original));
    REQUIRE(f.store->Acknowledge(replace.op, "accepted", 8));
    if (!pull_first)
      REQUIRE(f.store->ApplyRemote(f.authority, original));
    REQUIRE(f.store->ApplyRemote(f.authority, original));
    REQUIRE(f.store->Acknowledge(replace.op, "duplicate", 8));
    f.Restart();
    REQUIRE(f.db->Scalar("SELECT title FROM surf_history_visits") == "D");
    REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "1");
    auto final = f.Seal();
    REQUIRE(final.base_seq == "8" && final.payload == "payload D");
    REQUIRE(f.store->Acknowledge(final.op, "accepted", 9));
    REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_desired") == "0");
    original.title = "remote title";
    original.payload = "remote payload";
    original.revision = 10;
    REQUIRE(f.store->ApplyRemote(f.authority, original));
    REQUIRE(f.db->Scalar("SELECT title FROM surf_history_visits") ==
            "remote title");
    REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
  }
}
void DelayedReceiptAfterClearRegression() {
  Fixture f;
  f.Enable();
  f.Capture();
  auto op = f.Seal();
  REQUIRE(f.store->LearnClear(f.authority, 2));
  f.Restart();
  REQUIRE(f.store->Acknowledge(op.op, "duplicate", 7));
  f.Restart();
  REQUIRE(!f.store->RecoverLocalOnly(f.RecordFor().entity));
  REQUIRE(f.db->Scalar("SELECT payload||url||title FROM surf_history_visits")
              .empty());
}
void LaterRemoteTitleWinsAfterOwnReceipt() {
  for (bool pull_first : {false, true}) {
    Fixture f;
    f.Enable();
    auto local = f.Capture();
    auto create = f.Seal();
    REQUIRE(f.store->Acknowledge(create.op, "accepted", 7));
    REQUIRE(f.store->UpdateTitle(local, "local B", "payload B"));
    auto replace = f.Seal();
    auto remote = f.RecordFor();
    remote.title = "remote C";
    remote.payload = "payload C";
    remote.revision = 9;
    if (pull_first)
      REQUIRE(f.store->ApplyRemote(f.authority, remote));
    REQUIRE(f.store->Acknowledge(replace.op, "accepted", 8));
    if (!pull_first)
      REQUIRE(f.store->ApplyRemote(f.authority, remote));
    f.Restart();
    REQUIRE(f.db->Scalar("SELECT title FROM surf_history_visits") ==
            "remote C");
    REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_outbox") == "0");
    REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_desired") == "0");
    REQUIRE(f.db->Scalar("SELECT count(*) FROM surf_history_confirmed") == "0");
  }
}
void DesiredMigrationRegression() {
  Fixture f;
  f.Enable();
  auto id = f.Capture();
  f.Seal();
  REQUIRE(f.store->UpdateTitle(id, "later", "later payload"));
  REQUIRE(f.db->Execute("DROP TABLE surf_history_desired"));
  REQUIRE(f.db->Execute(
      "UPDATE surf_history_meta SET value='1' WHERE key='schema'"));
  f.Restart();
  REQUIRE(f.db->Scalar(
              "SELECT value FROM surf_history_meta WHERE key='schema'") == "2");
  REQUIRE(f.db->Scalar("SELECT title FROM surf_history_desired") == "later");
  REQUIRE(f.db->Scalar("SELECT wire FROM surf_history_outbox") ==
          std::string("wire\0bytes", 10));
}
int main() {
  try {
    NumericAuthorityRegression();
    ClearClassificationRegression();
    LocalClearQuarantineRegression();
    TitleOrderingRegression();
    DesiredMigrationRegression();
    DelayedReceiptAfterClearRegression();
    LaterRemoteTitleWinsAfterOwnReceipt();
    std::cout << "7 storage repair groups passed (F1/F2/F3/F6, migration, "
                 "exact bytes).\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 1;
  }
}
