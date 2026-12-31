/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Defiant Storage Postgres.
 *
 * Ghoti.io Defiant Storage Postgres is free software: you can redistribute it
 * and/or modify it under the terms of the GNU Lesser General Public License
 * version 3 as published by the Free Software Foundation.
 *
 * Ghoti.io Defiant Storage Postgres is distributed in the hope that it will be
 * useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
 * General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The port's entity conformance suite (model.inc), the purchase-order fixture
 * included, and its key store suite (keystore.inc), on a Postgres server. Each
 * store gets schemas of its own, dropped when it closes, and its backend is
 * tee'd (model_util.h): every query the suite asks is also answered by
 * gdefstor_model_scan() over the same rows, and a difference fails the test
 * that asked it. Key stores live in a database of their own.
 */

#include <gtest/gtest.h>

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/defiant-storage/defiant-storage.h>
#include <ghoti.io/defiant-storage-postgres/defiant-storage-postgres.h>

#include "model_util.h"
#include "pg_rig.h"

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

struct Opened {
  std::string conninfo;
  std::string prefix;
  tee::Tee * tee = nullptr;
};

/* The allocation-failure sweeps open and close stores from several threads at
 * once (model.inc), so the table of open stores is locked. */
std::map<GDEFSTOR_Store *, Opened> & Stores() {
  static std::map<GDEFSTOR_Store *, Opened> m;
  return m;
}

std::mutex & StoresLock() {
  static std::mutex m;
  return m;
}

/* Key stores are closed by the suite itself; their schemas go at exit. */
std::vector<std::string> & KeyPrefixes() {
  static std::vector<std::string> v;
  return v;
}

void Refused(void * ctx, int result, const char * text, size_t len) {
  (void)ctx;
  ADD_FAILURE() << "a schema was refused (" << result << "): "
                << std::string(text, len);
}

/* The state of the planner the stores below are opened into. The sweeps run
 * with their tables never analyzed, as every other case here does, and again
 * in each of the other two. */
enum Plans { kAsOpened, kAnalyzed, kGenericPlan };
Plans g_plans = kAsOpened;
long g_analyzes = 0;

}  // namespace

void (*ModelBackendHook)(GDEFSTOR_ModelBackend *) = nullptr;

extern "C" GDEFSTOR_Result ModelOpen(GDEFSTOR_Store ** out,
    const GDEFSTOR_Allocator * alloc) {
  Opened o;
  o.conninfo = pgrig::ThreadConninfo();
  o.prefix = pgrig::NewPrefix();
  if (g_plans == kGenericPlan) {
    o.conninfo += " options='-c plan_cache_mode=force_generic_plan'";
  }
  GDEFSPG_Options opts = pgrig::Options(o.conninfo, o.prefix);
  opts.on_refusal = Refused;
  /* A concurrent index build waits for every older transaction in the
   * database; a case that holds one write open while another commits would
   * wait the whole default for nothing. */
  opts.lock_timeout_ms = 2000;
  GDEFSTOR_ModelBackend model;
  GDEFSPG_Result rc = gdefspg_model_backend(&opts, alloc, &model);
  if (rc != GDEFSPG_OK) {
    return pgrig::ToPort(rc);
  }
  o.tee = new tee::Tee();
  o.tee->on_disagree = [](const std::string & what) {
    ADD_FAILURE() << "the compiled query and the reference scan disagree:\n"
                  << what;
  };
  if (g_plans == kAnalyzed) {
    std::string conninfo = o.conninfo;
    o.tee->before_query = [conninfo]() {
      pgrig::Side side(conninfo);
      PGresult * r = PQexec(side.c, "ANALYZE");
      EXPECT_EQ(PGRES_COMMAND_OK, PQresultStatus(r));
      PQclear(r);
      g_analyzes++;
    };
  }
  GDEFSTOR_ModelBackend teed = tee::TeeOf(o.tee, model);
  if (ModelBackendHook != nullptr) {
    ModelBackendHook(&teed);
  }
  GDEFSTOR_Result port = gdefstor_store_open(&teed, alloc, nullptr, out);
  if (port != GDEFSTOR_OK) {
    model.destroy(model.ctx);
    delete o.tee;
    return port;
  }
  {
    std::lock_guard<std::mutex> hold(StoresLock());
    Stores()[*out] = o;
  }
  return GDEFSTOR_OK;
}

extern "C" void ModelClose(GDEFSTOR_Store * store) {
  Opened o;
  bool known = false;
  {
    std::lock_guard<std::mutex> hold(StoresLock());
    auto it = Stores().find(store);
    if (it != Stores().end()) {
      o = it->second;
      known = true;
      Stores().erase(it);
    }
  }
  gdefstor_store_destroy(store);
  if (!known) {
    return;
  }
  EXPECT_EQ(0, o.tee->disagreements) << o.tee->first_disagreement;
  delete o.tee;
  pgrig::DropPrefix(o.conninfo, o.prefix);
}

GDEFSTOR_Result KeyStoreOpen(const GDEFSTOR_KeyCipher * cipher,
    GDEFSTOR_KeyStore ** out) {
  std::string prefix = pgrig::NewPrefix();
  KeyPrefixes().push_back(prefix);
  GDEFSPG_Options opts = pgrig::Options(pgrig::S().keys_conninfo, prefix);
  opts.on_refusal = Refused;
  return pgrig::ToPort(gdefspg_keystore_create(&opts, cipher, nullptr, out));
}

#include "model.inc"
namespace model_conformance {
/* The widest trees of the sweep pass the statement bound. */
const int kNestedSweepLimited = 24;
#include "nested.inc"
#include "membership.inc"
} // namespace model_conformance
#include "keystore.inc"

/* ---- the sweeps again, after ANALYZE and with a generic plan ------------- */

namespace {

template <class Base>
class Planned : public Base, public ::testing::WithParamInterface<Plans> {
 protected:
  void SetUp() override {
    g_plans = this->GetParam();
    Base::SetUp();
  }
  void TearDown() override {
    Base::TearDown();
    g_plans = kAsOpened;
  }
};

std::string PlanName(const ::testing::TestParamInfo<Plans> & info) {
  return info.param == kAnalyzed ? "Analyzed" : "GenericPlan";
}

using PlannedMembership = Planned<model_conformance::membership::ModelMembership>;
using PlannedNested = Planned<model_conformance::nested::ModelNestedSweep>;

TEST_P(PlannedMembership, TheSweepsHold) {
  long before = g_analyzes;
  AColumnAgainstEveryKindOfOperandOfTheRecord();
  AColumnAgainstTheCreatorTheIdAndANumber();
  AColumnInOtherRelations();
  ARowNotTiedToAColumnOfTheRecord();
  if (GetParam() == kAnalyzed) {
    EXPECT_GT(g_analyzes, before);
  }
}

TEST_P(PlannedNested, TheSweepHolds) {
  long before = g_analyzes;
  RunSweep();
  if (GetParam() == kAnalyzed) {
    EXPECT_GT(g_analyzes, before);
  }
}

INSTANTIATE_TEST_SUITE_P(Plans, PlannedMembership,
    ::testing::Values(kAnalyzed, kGenericPlan), PlanName);
INSTANTIATE_TEST_SUITE_P(Plans, PlannedNested,
    ::testing::Values(kAnalyzed, kGenericPlan), PlanName);

}  // namespace

/* ---- two writers, one narrowing a target list ----------------------------- */

namespace {

using namespace model_conformance;

/* Two stores on one tenant of one set of schemas, as two processes hold. */
struct TwoStores {
  std::string conninfo = pgrig::ThreadConninfo();
  std::string prefix = pgrig::NewPrefix();
  GDEFSTOR_Store * a = nullptr;
  GDEFSTOR_Store * b = nullptr;

  void Open(GDEFSTOR_Store ** out) {
    GDEFSPG_Options opts = pgrig::Options(conninfo, prefix);
    opts.on_refusal = Refused;
    opts.lock_timeout_ms = 2000;
    GDEFSTOR_ModelBackend model;
    ASSERT_EQ(GDEFSPG_OK, gdefspg_model_backend(&opts, nullptr, &model));
    ASSERT_EQ(GDEFSTOR_OK,
        gdefstor_store_open(&model, nullptr, nullptr, out));
  }
  ~TwoStores() {
    gdefstor_store_destroy(a);
    gdefstor_store_destroy(b);
    pgrig::DropPrefix(conninfo, prefix);
  }
};

GDEFSTOR_Result SaveRelated(GDEFSTOR_Write * w, uint64_t base,
    const char * target) {
  GDEFSTOR_Tree * t = Build(Related(target));
  GDEFSTOR_RevisionMeta m = model_conformance::Meta();
  uint64_t rev = 0;
  GDEFSTOR_Result rc = gdefstor_entity_save(w, "p1", 2, base, &m, kLang,
      kLangLen, t, &rev);
  gdefstor_tree_free(t);
  return rc;
}

/* A write that failed in the operation never commits. */
GDEFSTOR_Result End(GDEFSTOR_Write * w, GDEFSTOR_Result op) {
  if (op == GDEFSTOR_OK) {
    return gdefstor_write_commit(w);
  }
  gdefstor_write_abort(w);
  return op;
}

/* One store narrows `related` to posts while the other points p1 at a page,
 * each before either commits, in both orders of the calls and of the commits:
 * one of the two commits, the other meets the conflict, which this backend
 * reports as it does every one the server resolves, ERR_BUSY (try again),
 * and no post is left pointing where its type does not allow. */
TEST(PgTargetWriters, ANarrowingAndASaveOfTheDroppedTypeDoNotBothCommit) {
  for (int order = 0; order < 4; order++) {
    SCOPED_TRACE("order " + std::to_string(order));
    const bool save_first = (order & 1) != 0;
    const bool saver_commits_first = (order & 2) != 0;
    TwoStores s;
    s.Open(&s.a);
    s.Open(&s.b);
    SpecHolder page(kPageType, {F("title", GDEFSTOR_FIELD_TEXT)});
    SpecHolder tag(kTagType, {F("title", GDEFSTOR_FIELD_TEXT)});
    SpecHolder post(kPost, PostType());
    SpecHolder narrow(kPost, PostType({kPost}));
    GDEFSTOR_Write * w = nullptr;
    ASSERT_EQ(GDEFSTOR_OK,
        gdefstor_write_begin(s.a, kTenant, 2, nullptr, &w));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_type_declare(w, &page.spec));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_type_declare(w, &tag.spec));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_type_declare(w, &post.spec));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_entity_create(w, kPageType,
        std::strlen(kPageType), "g1", 2, "u1", 2, 500, nullptr));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_entity_create(w, kPost,
        std::strlen(kPost), "p1", 2, "u1", 2, 500, nullptr));
    ASSERT_EQ(GDEFSTOR_OK, SaveRelated(w, 0, "p1"));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_write_commit(w));

    GDEFSTOR_Write * narrower = nullptr;
    GDEFSTOR_Write * saver = nullptr;
    ASSERT_EQ(GDEFSTOR_OK,
        gdefstor_write_begin(s.a, kTenant, 2, nullptr, &narrower));
    ASSERT_EQ(GDEFSTOR_OK,
        gdefstor_write_begin(s.b, kTenant, 2, nullptr, &saver));
    GDEFSTOR_Result narrowing = GDEFSTOR_OK;
    GDEFSTOR_Result saving = GDEFSTOR_OK;
    if (save_first) {
      saving = SaveRelated(saver, 1, "g1");
      narrowing = gdefstor_type_declare(narrower, &narrow.spec);
    } else {
      narrowing = gdefstor_type_declare(narrower, &narrow.spec);
      saving = SaveRelated(saver, 1, "g1");
    }
    if (saver_commits_first) {
      saving = End(saver, saving);
      narrowing = End(narrower, narrowing);
    } else {
      narrowing = End(narrower, narrowing);
      saving = End(saver, saving);
    }
    EXPECT_NE(narrowing == GDEFSTOR_OK, saving == GDEFSTOR_OK)
        << "narrowing " << narrowing << ", saving " << saving;
    EXPECT_EQ(GDEFSTOR_ERR_BUSY,
        narrowing == GDEFSTOR_OK ? saving : narrowing)
        << "narrowing " << narrowing << ", saving " << saving;

    GDEFSTOR_Type * type = nullptr;
    GDEFSTOR_Tree * tree = nullptr;
    GDEFSTOR_FieldInfo info;
    std::memset(&info, 0, sizeof info);
    info.size = sizeof info;
    size_t at = 0;
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_type_get(s.a, kTenant, 2, kPost,
        std::strlen(kPost), &type));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_type_find(type, "related", 7, &at));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_type_field(type, at, &info));
    ASSERT_EQ(GDEFSTOR_OK, gdefstor_entity_tree(s.a, kTenant, 2, "p1", 2,
        kLang, kLangLen, 0, &tree));
    Node now = Read(tree);
    if (info.target_count == 1) {
      EXPECT_EQ("p1", now.vals["related"].b);
    } else {
      EXPECT_EQ("g1", now.vals["related"].b);
    }
    gdefstor_tree_free(tree);
    gdefstor_type_free(type);
  }
}

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  int rc = pgrig::RunAll();
  if (pgrig::Running()) {
    for (const std::string & p : KeyPrefixes()) {
      pgrig::DropPrefix(pgrig::S().keys_conninfo, p);
    }
  }
  return rc;
}
