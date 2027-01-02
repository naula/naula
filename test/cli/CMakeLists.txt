# The commands with a forge a test describes and file urls allowed, as the naula program and as git-remote-naula.
add_library(naula_cli_testing STATIC EXCLUDE_FROM_ALL ${NAULA_CLI_SOURCES} ${PROJECT_SOURCE_DIR}/src/cli/test_forge.c
    ${PROJECT_SOURCE_DIR}/src/cli/test_tool_pins.c)
target_compile_definitions(naula_cli_testing PUBLIC NAULA_TEST_HOOKS)
naula_command_library(naula_cli_testing)

add_executable(naula_cli_test EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/src/cli/main.c)
target_link_libraries(naula_cli_test PRIVATE naula_cli_testing naula_allocator $<$<PLATFORM_ID:Windows>:shell32>)
set_target_properties(naula_cli_test PROPERTIES OUTPUT_NAME naula RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/program)
naula_strict_warnings(naula_cli_test)

# Leaves an unfinished journal the way a process that died would, through the applier's test hooks.
add_executable(stopped_step EXCLUDE_FROM_ALL stopped_step.c)
target_include_directories(stopped_step PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(stopped_step PRIVATE NAULA_TEST_HOOKS)
target_link_libraries(stopped_step PRIVATE naula_test_hooks naula_allocator)
naula_strict_warnings(stopped_step)

add_executable(cli_test cli_test.c cli_fixture.c redirecting_home.c ${PROJECT_SOURCE_DIR}/test/http_fixture.c)
add_dependencies(cli_test naula_cli_test stopped_step)
target_include_directories(cli_test PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(cli_test PRIVATE naula_git naula naula_allocator Threads::Threads)
if(WIN32)
    target_link_libraries(cli_test PRIVATE ws2_32)
endif()
target_compile_definitions(cli_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}" NAULA_CMAKE="${CMAKE_COMMAND}"
    NAULA_STOPPED_STEP="$<TARGET_FILE:stopped_step>")
naula_strict_warnings(cli_test)
# The driver builds paths and JSON in fixed buffers sized for its own fixtures; GCC cannot see those bounds.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(cli_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()

set(NAULA_CLI_HOME "${CMAKE_CURRENT_BINARY_DIR}/home")
file(MAKE_DIRECTORY "${NAULA_CLI_HOME}")
# Git for Windows stops at MAX_PATH inside nested checkouts unless told otherwise; other systems ignore the key.
# naula's own git children never see GIT_CONFIG_GLOBAL, so the same settings sit where git looks under HOME too.
# A commit leaves git maintenance running behind it, whose lock would come and go in a folder a test compares.
foreach(config IN ITEMS gitconfig .gitconfig)
    file(WRITE "${NAULA_CLI_HOME}/${config}"
        "[core]\n\tlongpaths = true\n[init]\n\tdefaultBranch = main\n[user]\n\tname = Fixture\n\temail = fixture@example.invalid\n[maintenance]\n\tauto = false\n")
endforeach()
set(NAULA_CLI_ENVIRONMENT "NAULA_SECRETS=${CMAKE_CURRENT_BINARY_DIR}/secrets;HOME=${NAULA_CLI_HOME};USERPROFILE=${NAULA_CLI_HOME};XDG_CONFIG_HOME=${NAULA_CLI_HOME}/xdg;GIT_CONFIG_GLOBAL=${NAULA_CLI_HOME}/gitconfig;GIT_CONFIG_NOSYSTEM=1;CI=;GITHUB_ACTIONS=")

foreach(name IN ITEMS check_refuses_a_rebased_root check_warns_on_a_narrow_at_and_prints_the_line
        check_warns_on_a_url_dependency check_refuses_an_owner_repo_literal_outside_exempt_places
        siblings_clones_nested_paths a_first_check_never_starts_git_for_each_commit siblings_refuses_a_copy a_copy_never_rewrites_the_true_repos_file
        siblings_places_what_nested_names_at_the_dependencys_own_commits
        a_nested_name_the_dependency_does_not_list_is_refused a_copied_entry_is_warned_of
        a_nested_name_never_means_a_copied_entry a_nested_name_of_two_entries_is_refused nested_dependencies_on_disk_need_no_home
        nested_dependencies_without_a_path_need_no_home_once_there a_dead_home_of_one_dependency_blocks_no_other
        a_home_that_is_down_is_no_error_of_a_nested_name an_entry_that_cannot_be_read_blocks_no_other_name an_unreadable_entry_before_the_one_named_is_passed_over
        nested_is_read_from_the_commit_and_never_from_the_hosts_word nested_beside_a_url_is_refused_by_check_too
        a_copied_entry_deeper_down_is_named_whole
        update_moves_every_dependency_to_the_tip_of_its_branch update_never_moves_a_pin_back_or_aside
        update_leaves_a_pin_its_task_holds update_moves_a_repo_not_on_naula_only_when_named
        update_turns_copied_entries_into_nested update_names_every_home_in_at
        update_keeps_a_copy_inside_a_copy_that_stays
        update_names_homes_that_diverged
        update_ends_red_on_a_rewritten_history_of_a_nested_repo
        update_says_a_folder_is_unknown_where_a_home_is_down
        update_folds_no_copy_that_says_more_than_its_place
        update_keeps_a_home_that_is_only_down
        update_leaves_a_pin_whose_new_commit_drops_a_nested_name
        update_goes_on_past_a_home_that_is_down
        update_keeps_the_folder_of_a_dependency_that_changed_its_name
        update_takes_the_newest_commit_that_passed
        update_leaves_a_pin_where_nothing_newer_passed
        update_takes_the_tip_of_a_repo_without_ci
        update_never_goes_back_to_an_older_passed_commit
        update_never_goes_aside_to_a_passed_commit_without_the_pin
        update_says_when_checks_cannot_be_read
        update_counts_a_green_run_on_another_branch
        update_judges_a_repo_not_on_naula_by_the_same_rule
        update_goes_by_the_file_of_the_commit_it_takes
        update_keeps_the_folder_by_the_name_of_the_commit_it_takes
        update_looks_at_no_more_than_fifty_commits
        update_takes_a_commit_that_passed_at_one_home
        update_takes_the_tip_where_no_home_has_ci
        update_names_the_gravest_answer_of_its_homes
        update_leaves_a_pin_where_a_home_cannot_be_read
        update_leaves_a_pin_where_a_home_was_not_heard
        update_judges_each_home_on_its_own_development_branch
        update_moves_by_another_host_where_one_is_spent
        update_leaves_a_pin_where_a_spent_host_may_know_more
        update_needs_no_host_after_the_checks
        update_moves_a_repo_whose_file_was_never_naulas
        update_counts_the_commits_of_the_branchs_own_line
        update_names_the_commit_whose_nested_names_fail
        update_never_takes_a_tip_that_dropped_its_ci
        update_never_takes_a_commit_whose_file_cannot_be_read
        update_asks_a_home_that_is_gone_once_more_than_resolving_does
        update_asks_a_spent_host_once_and_leaves_the_rest
        update_says_why_a_copy_stays sync_is_a_no_op_on_a_laid_out_root
        hold_adds_an_org_and_lays_it_out init_keeps_the_quiet_list_of_a_root_not_yet_made a_released_orgs_link_goes_with_the_last_of_its_clones an_empty_repo_named_like_an_org_is_only_noted an_org_four_levels_down_is_found_again a_plain_folder_the_clones_leave_makes_way_for_the_orgs_link a_plain_folder_with_a_persons_file_keeps_the_orgs_place a_category_of_an_orgs_name_makes_way_once_its_rule_is_changed a_renamed_entry_leaves_no_folder_of_the_org_inside_it a_released_orgs_link_goes_with_the_last_clone_of_the_org_inside_it what_a_released_org_leaves_is_named_once_another_takes_its_name release_removes_an_orgs_links_but_never_a_dirty_clone
        clone_names_the_folder_by_twelve_hex siblings_refuses_a_link_in_its_own_siblings_folder
        siblings_refuses_a_link_a_dependency_tracks siblings_compares_paths_ignoring_case
        siblings_checks_every_commit_on_its_own_home_before_cloning siblings_stops_a_fetch_past_its_byte_limit
        siblings_removes_a_held_temporary_pack_of_a_stopped_fetch
        siblings_keeps_a_temporary_pack_that_was_there_before_the_fetch
        siblings_waits_for_another_runs_lock_on_the_history_cache siblings_fetches_beside_a_lock_file_no_run_holds
        siblings_fetches_into_one_cache_one_run_at_a_time
        sync_refuses_while_a_listed_repo_is_unread clone_of_a_refused_repo_writes_nothing
        check_passes_the_adoption_of_an_existing_repo check_refuses_a_shallow_checkout
        check_fails_closed_past_its_finding_limit check_takes_zeros_as_no_previous check_ignores_an_inherited_git_dir
        check_prints_findings_as_json_with_the_verdict check_exempts_uses_only_as_a_step_key
        check_reads_a_repo_in_a_folder_named_outside_the_code_page sync_resumes_a_move_with_its_memory_bank
        the_folder_of_a_renamed_entry_moves_journalled_with_its_memory_banks
        check_counts_an_unheard_home_as_unverifiable sync_takes_the_lock_before_cloning
        init_and_sync_take_a_root_with_a_trailing_separator sync_skips_a_fork_whose_parent_serves_its_id
        sync_keeps_our_repo_when_a_stated_home_holds_another_repo sync_notes_an_empty_repo_as_unadopted
        sync_keeps_a_linked_copys_checkout_from_a_fork_of_its_id an_acceptance_is_recorded_though_another_repo_is_refused sync_refuses_a_fork_taking_a_checkout_naula_linked
        sync_refuses_an_empty_repo_naula_linked release_keeps_an_edited_one_line_rules_file
        sync_refuses_a_fork_of_our_name_in_another_held_account
        sync_moves_nothing_when_our_repo_beside_a_fork_of_its_name_is_made_a_copy
        sync_converges_after_a_home_refused_the_rename
        a_home_that_moved_after_the_plan_takes_no_push
        a_home_that_moved_after_the_plan_takes_no_rename
        a_home_that_moved_after_the_plan_takes_no_settings
        a_serving_home_that_moved_after_the_plan_gives_no_branches
        a_home_that_moved_after_the_plan_is_not_transferred
        a_home_somebody_moved_where_the_file_wants_it_is_taken_by_the_next_sync
        a_home_whose_host_still_shows_the_account_it_left_takes_its_settings
        no_mirror_is_made_while_the_serving_home_is_elsewhere
        no_mirror_is_made_while_the_serving_home_is_silent
        a_serving_home_left_out_after_its_rename_is_found_again
        branches_come_from_the_address_the_serving_home_has_now
        branches_fetched_while_the_address_changed_are_sent_nowhere
        sync_reconciles_from_the_true_tip_and_catches_up_stale_homes resolve_prints_tip_and_admitted_as_json
        two_homes_extended_while_each_was_down_diverge_and_resolve_prints_the_merge
        rename_is_refused_before_push_when_a_home_has_the_name
        rename_is_refused_for_a_reusable_workflow_repo transfer_moves_the_checkout_only_across_orgs
        new_and_sync_push_to_no_address_a_host_redirects_to
        planned_move_creates_the_new_home_and_pushes_every_ref retire_refuses_while_a_dependent_lacks_the_new_home
        retire_refuses_while_the_old_home_times_out retire_archives_only_after_the_listing_commit_is_pushed
        adopt_keeps_paths_and_repeats adopt_is_idempotent adopt_proposes_the_fork_exception_on_a_shared_root
        adopt_drops_claims_and_place new_creates_every_home_and_the_link add_writes_id_at_and_commit
        reconcile_refuses_a_home_no_held_org_owns reconcile_creates_in_a_held_account_without_acceptance
        sync_of_an_org_reconciles_only_its_repos adopt_refuses_to_invent_an_org adopt_takes_the_home_and_the_name_from_the_remote
        adopt_takes_the_home_from_an_ssh_remote adopt_shows_no_credential_of_a_remote stamp_finds_the_home_of_an_ssh_clone
        a_literal_names_a_repo_the_org_holds an_org_of_products_may_name_its_repos_in_code
        only_files_where_a_literal_executes_are_checked
        a_name_after_a_slash_is_a_path
        an_owner_and_name_after_a_host_stay_a_literal
        a_package_scope_is_no_literal
        a_climb_after_an_unknown_variable_is_not_judged
        an_implementation_behind_its_standard_is_a_note_on_a_feature_branch_and_an_error_on_development
        a_pinned_implementation_behind_is_only_noted_on_development
        an_implementation_outside_its_standard_is_unsupported
        a_dependency_pinned_behind_its_standard_is_behind
        behind_is_an_error_on_the_default_branch_of_a_repo_without_development
        a_dependency_pinned_below_oldest_is_unsupported_unless_pinned_by_a_task
        lowering_or_dropping_a_standard_is_refused_and_raising_oldest_is_noted
        an_item_below_version_is_behind_per_name
        an_item_naming_a_name_the_repo_does_not_own_is_unsupported
        an_item_naming_a_retired_name_is_unsupported
        deleting_an_entry_not_retired_at_the_base_is_dropped
        a_required_standard_with_no_item_is_missing_on_the_working_branch
        a_required_standard_with_no_item_is_a_note_elsewhere
        a_waived_item_is_noted_every_run
        an_org_below_inherits_the_required_standards_repos
        a_required_registry_unreadable_is_unverifiable
        a_registry_raises_a_standard_and_its_own_item_in_one_push
        a_registry_raising_a_standard_alone_is_behind_itself
        a_registry_adds_and_retires_a_required_standard_with_its_own_item
        a_registry_dropping_an_unretired_standard_with_its_own_item_is_refused
        a_copy_of_the_registry_never_decides_what_the_org_requires_of_it
        a_mirror_of_the_registry_is_judged_as_the_registry
        a_registry_naming_a_standard_it_does_not_declare_is_told_of_the_change
        a_registry_whose_host_budget_is_spent_is_unverifiable
        a_dependency_whose_host_budget_is_spent_stays_unresolved
        a_required_registry_no_credential_can_read_is_unverifiable
        an_implementation_of_a_registry_no_credential_can_read_is_unverifiable
        an_implementation_whose_home_serves_another_repo_is_unresolved
        a_dependency_no_credential_can_read_stays_unresolved
        a_registry_implementing_its_own_required_standards_is_accepted
        an_implementation_whose_standard_is_half_heard_is_unverifiable
        a_pin_whose_standard_is_half_heard_is_unverifiable
        a_pin_answered_only_from_the_cache_is_unverifiable
        a_pin_whose_listed_home_is_silent_is_unverifiable
        an_implementation_naming_part_of_its_homes_is_narrow
        a_force_push_lowering_the_standard_is_judged_against_the_replaced_tip
        a_pin_above_its_standards_tip_says_the_standard_was_lowered
        a_pin_whose_file_cannot_be_read_is_unresolved
        a_pin_by_url_to_a_standard_repo_is_judged
        an_undecided_working_branch_is_warned
        the_clone_decides_the_working_branch_without_a_place
        a_format_one_repo_in_the_account_claims_nothing
        a_repo_adopting_and_moving_in_one_version_resolves_and_transfers
        sync_says_the_metadata_members_the_host_took
        new_takes_visibility_and_resources_from_the_org
        sync_dry_run_writes_nothing_and_says_what_the_real_run_does
        adopt_derives_the_id_of_a_dependency_still_on_format_one
        sync_never_serves_from_a_hint_the_checkout_never_listed
        sync_pushes_into_a_home_outside_the_root_only_once_accepted
        sync_pushes_into_a_held_accounts_home_without_acceptance transfer_refuses_a_source_never_accepted
        sync_never_serves_from_a_dropped_home_never_accepted sync_never_accepts_a_home_it_only_found
        sync_writes_metadata_only_into_a_home_the_run_may_write
        check_enforces_only_the_naming_an_org_states naming_applies_downward_to_a_suborg
        a_parent_that_does_not_list_the_org_imposes_nothing naming_of_an_org_not_holding_the_account_is_refused
        naming_of_an_unheard_org_fails_closed naming_refuses_a_name_another_account_of_the_org_holds
        shared_repo_depending_on_an_application_repo_is_refused an_org_without_naming_gets_the_shape_only
        every_naula_remote_naula_sets_carries_naula_at
        naming_keeps_uniqueness_an_error_in_an_account_the_repo_lists
        a_repo_whose_account_no_org_holds_gets_the_shape_only
        a_member_of_naming_another_org_cannot_relax_the_accounts_own
        the_working_tree_cannot_take_a_repo_out_of_its_org
        deleting_repo_json_sheds_no_rule
        a_declarer_in_an_account_others_confirm_is_contested
        naming_refuses_an_org_nested_past_its_depth
        naming_refuses_orgs_that_name_each_other_as_parents
        an_unreadable_repo_file_in_the_account_fails_closed
        a_second_declaring_repo_in_the_account_is_refused
        a_dependency_outside_the_orgs_is_never_scanned
        a_rename_is_found_under_the_name_it_starts_from
        a_home_the_push_admits_is_still_proposed
        an_ordinary_push_with_a_home_in_another_org_passes
        a_new_branch_at_the_working_tip_proposes_nothing
        a_new_branch_at_the_working_tip_with_an_unheard_other_home_passes
        a_new_branch_with_a_commit_meets_the_working_branch
        a_copy_reads_only_its_own_org
        an_unreadable_home_of_the_original_is_unverifiable
        a_force_push_whose_previous_tip_is_gone_is_warned
        a_force_push_dropping_the_file_is_refused_when_the_previous_tip_is_fetched
        a_red_push_proposing_a_home_becomes_the_next_push_base
        a_red_push_stating_an_id_becomes_the_next_push_base
        a_force_pushed_stated_id_at_a_home_of_the_original_is_refused
        a_force_pushed_stated_id_dropping_the_other_home_is_refused
        a_merge_never_hides_an_adopted_ancestor
        a_personal_account_proposed_as_a_home_is_refused
        a_force_push_adding_an_unheld_home_is_refused
        a_copy_of_the_declaring_repo_in_its_account_claims_nothing
        a_web_home_is_warned
        a_move_behind_70_versions_is_still_read
        h1_a_copy_serving_its_own_file_never_decides_the_org
        h1_a_proposed_home_in_an_unheld_account_is_refused
        h2_a_move_behind_33_url_only_commits_is_judged_at_its_home
        h3_a_deletion_behind_33_commits_is_refused
        h4_a_stated_id_at_a_home_of_the_original_is_refused
        h4_a_stated_id_inside_the_original_history_is_refused
        h4_a_deletion_after_a_stated_id_is_refused
        a_place_that_never_served_x_unstated_may_state_its_first_own_commit
        a_place_whose_number_was_an_admitted_home_of_x_may_never_state_an_id
        a_mirror_never_listed_as_a_home_may_state_its_first_own_commit
        with_no_witness_a_stated_id_on_a_new_branch_is_the_single_home_residual
        a_home_outside_the_tree_needs_incoming
        a_repo_whose_home_no_org_holds_may_propose_any_home
        a_home_in_an_account_no_org_holds_needs_incoming
        fork_conditions_are_judged_once_at_the_stating_version
        a_force_push_is_judged_against_base_and_merge_base
        an_all_zero_previous_falls_back_to_the_merge_base
        home_is_matched_by_lookup_to_account_and_id
        an_unreadable_other_home_warns_and_never_fails
        adoption_required_comes_from_the_declaration
        a_check_without_home_notes_home_unknown
        a_copy_running_the_check_is_noted_not_a_home_and_judged_by_its_own_accounts_org
        confirms_a_home_derived_from_its_org
        refuses_a_derived_home_whose_account_org_does_not_place_it
        rename_with_a_defaulted_import_name_is_refused_with_the_line
        check_notes_derivable_homes
        homes_derivable_is_never_noted_on_a_list_that_drops_a_home
        siblings_reads_import_name_from_the_dependency_at_its_commit
        an_entry_without_path_for_such_a_pin_is_refused
        adopt_leaves_out_what_is_derivable
        adopt_writes_path_for_a_pin_whose_file_gives_no_import_name
        a_derived_home_matches_its_account_ignoring_case
        deleting_homes_the_org_does_not_derive_is_refused
        add_refuses_a_repo_already_listed_with_a_path
        new_leaves_derivable_homes_unwritten
        a_change_is_never_name_taken_at_the_place_it_was_pushed_to
        siblings_finds_a_checked_out_dependency_offline
        siblings_never_reads_a_replaced_commit_under_siblings
        moving_out_of_shared_keeps_the_rule_for_that_push
        repos_merges_an_orgs_repos_by_id_across_its_accounts
        init_clones_once_a_repo_two_accounts_of_its_org_list
        init_refuses_a_fork_of_its_id_in_a_second_account_of_its_org
        init_reads_an_adopted_repos_custody_without_its_other_files
        init_reads_the_version_only_a_merge_holds_whatever_git_shows_of_merges
        init_reads_a_hundred_versions_of_a_file_without_the_whole_history
        init_reads_a_repo_whose_file_was_once_a_folder
        sync_refuses_a_repo_whose_file_is_a_folder_now
        sync_refuses_a_repo_whose_file_is_a_submodule_now
        repos_tries_a_home_again_alone_whose_fetch_beside_others_failed
        init_never_reads_a_repo_whose_host_keeps_a_version_of_its_file_back
        init_reads_an_unadopted_repos_id_from_its_commits_alone
        sync_reads_the_whole_history_where_the_commits_alone_are_broken
        init_never_asks_a_shallow_repo_for_the_commits_it_lacks
        sync_reads_the_whole_history_where_the_commits_alone_are_too_slow
        sync_reads_the_commits_alone_again_after_a_git_was_killed
        a_git_killed_over_the_config_leaves_no_host_in_the_commits_store
        sync_reads_a_whole_history_again_after_a_git_was_killed
        sync_never_gives_a_hand_made_clone_of_an_archived_repo_to_a_live_fork
        repos_never_answers_from_an_earlier_fetch_where_the_home_is_now_shallow
        sync_never_gives_an_archived_repos_checkout_to_a_live_fork_in_its_account
        sync_never_gives_an_archived_repos_checkout_to_a_live_fork_in_another_org
        init_skips_an_archived_fork_in_the_account_of_the_repo_it_forks
        sync_skips_an_archived_fork_in_the_account_of_another_org
        repos_lists_an_archived_fork_in_the_account_of_the_repo_it_forks_as_a_copy
        init_places_an_archived_repo_whose_file_it_cannot_read
        init_refuses_a_live_repo_whose_file_it_cannot_read
        init_skips_an_unadopted_fork_in_a_second_account_of_its_org
        init_skips_an_archived_fork_in_a_second_account_of_its_org
        init_skips_an_unadopted_fork_whose_account_is_listed_first
        one_unadopted_id_in_two_accounts_of_its_org_is_refused
        repos_lists_a_copy_in_another_account_with_its_verdict repos_leaves_out_an_account_the_org_does_not_hold
        repos_holds_an_archive_account_its_owner_vouches_for owning_one_of_the_two_accounts_confirms_nothing
        an_org_also_served_by_a_stranger_captures_no_owned_account
        a_repo_naming_another_org_wins_over_owning_its_account
        an_owner_the_host_does_not_name_confirms_nothing_and_is_no_complete_list
        two_held_orgs_listing_one_owned_account_hold_neither check_never_counts_an_owner_as_a_confirmation
        an_unheard_owner_changes_nothing_laid_out
        an_unheard_owner_gives_a_contested_account_to_no_org
        a_stated_home_that_stays_silent_is_still_counted
        a_listing_that_may_hide_repos_removes_nothing
        a_listing_made_with_no_credential_removes_nothing
        an_account_a_repo_confirms_waits_for_no_owner
        a_released_orgs_extra_account_waits_for_no_owner
        a_refused_role_of_the_declaring_account_keeps_what_is_laid_out
        a_refused_role_of_the_extra_account_keeps_what_is_laid_out
        a_host_that_tells_no_roles_any_more_keeps_what_is_laid_out
        a_refused_role_gives_its_account_to_no_rival
        a_denied_role_of_the_declaring_account_lets_go
        a_denied_role_of_the_extra_account_lets_go
        a_file_that_lists_an_account_no_more_lets_go
        a_run_asks_each_accounts_role_once
        a_listing_by_another_person_removes_nothing
        a_listing_by_a_member_removes_nothing
        a_repo_moved_by_hand_to_another_held_org_stays_where_it_is
        a_repo_moved_by_hand_to_an_account_no_org_holds_stays_where_it_is
        a_repo_moved_by_hand_reaches_its_new_org_the_way_the_run_says
        a_repo_stating_no_homes_moved_by_hand_is_laid_out_in_its_new_org
        a_checkout_the_fault_put_aside_comes_back_once_custody_settles_it
        a_repo_whose_number_goes_unheard_stays_where_it_is
        an_unheard_repo_that_confirms_an_account_lets_go_of_nothing
        a_declaring_repo_moved_by_hand_changes_nothing
        a_repo_moved_by_hand_beside_a_home_no_org_holds_stays_where_it_is
        hold_clears_the_link_naula_made_where_the_org_goes
        hold_refuses_a_link_naula_did_not_make_where_the_org_goes
        a_hold_killed_after_any_change_is_finished_by_the_next_run_1
        a_hold_killed_after_any_change_is_finished_by_the_next_run_2
        a_hold_killed_after_any_change_is_finished_by_the_next_run_3
        a_hold_killed_after_any_change_is_finished_by_the_next_run_4
        a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_1
        a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_2
        a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_3
        a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_4
        a_dry_run_says_the_link_that_makes_way_for_an_org_once
        a_settled_fork_never_takes_an_unsettled_repos_checkout
        an_archived_fork_never_takes_the_checkout_of_a_repo_that_left
        an_archived_fork_in_the_same_org_never_takes_the_checkout_of_a_repo_that_left
        an_adopted_fork_never_takes_the_checkout_of_a_repo_that_left
        an_unadopted_fork_never_takes_the_checkout_of_a_repo_that_left
        a_fork_in_the_same_org_never_takes_the_checkout_of_a_repo_that_left
        a_fork_never_takes_the_checkout_of_a_repo_settled_elsewhere
        a_clone_made_by_hand_keeps_its_link_when_its_repo_is_moved
        a_kept_repo_moved_by_hand_stops_nothing_else
        a_link_in_an_orgs_way_names_the_unsettled_repo_it_is_for
        an_unsettled_repo_keeps_its_link_while_its_org_is_renamed
        a_file_where_an_orgs_link_goes_stays_and_the_org_has_none
        a_folder_where_a_link_goes_stops_nothing_else
        a_linked_worktree_is_never_taken_for_the_checkout
        a_layout_run_prints_no_path_as_a_command_to_the_terminal
        a_layout_run_prints_no_word_of_a_host_as_a_command_to_the_terminal
        a_move_killed_before_its_worktrees_are_mended_is_finished_by_the_next_run
        a_move_killed_after_any_change_is_finished_by_the_next_run
        a_clone_whose_worktree_holds_a_submodule_is_not_moved
        a_worktree_lying_in_another_clone_is_mended_with_both
        a_worktree_of_a_clone_nested_in_a_moved_one_is_mended
        a_worktree_of_a_submodules_repo_is_mended
        a_stale_record_never_takes_another_clones_worktree
        a_worktree_renamed_by_hand_is_mended
        a_worktree_nobody_finds_is_named_with_the_way_to_mend_it
        no_rules_are_imported_through_a_folder_naula_did_not_make
        a_worktree_of_a_clone_outside_the_root_is_mended_on_both_sides
        a_clone_with_a_read_only_worktree_is_not_moved
        a_move_that_breaks_a_worktree_is_taken_back
        a_clone_whose_locked_worktree_is_gone_moves_once_it_is_unlocked
        a_worktree_that_fails_after_the_move_can_be_left_out
        a_clone_stays_while_the_record_of_a_lost_worktree_names_its_full_path
        a_clone_stays_for_such_a_record_though_another_repo_took_the_folder
        a_clone_stays_while_a_record_leaves_it_and_comes_back_by_its_name
        a_clone_whose_settings_name_its_full_path_is_not_moved
        a_clone_whose_settings_leave_it_and_come_back_is_not_moved
        a_clone_that_fails_after_its_move_is_put_back
        a_worktree_reached_by_two_paths_is_one
        a_copied_worktree_is_named_and_neither_is_to_be_removed
        a_clone_put_back_stops_neither_this_run_nor_the_next
        a_resumed_run_that_puts_a_clone_back_goes_on
        clones_moved_one_after_the_other_into_one_place_are_followed
        a_clone_put_back_keeps_its_link
        a_clone_put_back_keeps_no_release_from_its_end
        an_archived_clone_stays_for_a_worktree_whose_path_holds_a_line_break
        a_git_file_a_program_holds_open_is_said_to_be_held
        a_worktree_whose_path_holds_a_line_break_keeps_its_clone
        the_way_to_mend_a_lost_worktree_takes_over_no_other
        an_archived_clone_whose_worktree_was_renamed_is_never_removed
        an_archived_clone_with_a_living_worktree_is_never_removed
        a_second_clone_beside_the_checkout_stops_no_sync
        the_way_back_follows_what_the_file_says_now
        worktrees_held_by_relative_paths_are_mended_too
        sync_keeps_an_archived_repos_clone_and_links_it_below_archive
        sync_leaves_the_checkout_of_an_archived_repo_to_it
        a_clone_of_a_deleted_repo_is_never_taken_for_an_archived_one
        a_clone_of_a_hidden_repo_is_never_taken_for_an_archived_one
        a_clone_of_a_hidden_repo_is_never_taken_for_its_fork
        a_stray_clone_keeps_no_repo_from_its_own
        a_dry_run_removes_no_folder_another_hand_made
        a_clone_from_an_unknown_host_stays_whatever_its_file_states
        what_a_clone_of_no_known_host_is_told_is_true
        a_clone_is_its_repos_by_every_url_of_a_known_host
        the_way_out_for_a_clone_of_ones_own_fork_works
        a_lost_worktree_that_held_a_submodule_does_not_keep_its_clone
        the_way_out_of_a_submodules_full_path_works
        a_clone_marked_bare_moves_with_its_worktrees
        the_way_out_of_an_old_unfinished_journal_works
        the_way_out_of_an_old_unfinished_journal_takes_the_memory_bank_along
        a_finished_removal_of_an_earlier_naula_stops_no_run
        two_new_repos_of_one_id_are_named_and_neither_is_cloned
        the_way_out_of_two_new_repos_of_one_id_works
        a_repo_laid_out_nowhere_is_not_cloned_where_its_fork_goes
        a_fork_with_its_own_clone_never_takes_an_unsettled_repos
        a_fork_never_takes_one_of_two_clones_of_an_unsettled_repo
        a_fork_never_takes_an_unsettled_repos_clone_for_one_found_later
        a_fork_with_its_own_clone_leaves_one_that_names_no_repo
        a_clone_from_a_host_naula_does_not_know_is_never_taken_by_its_first_commit
        several_clones_of_a_repo_all_stay_until_one_is_left
        a_toggle_made_by_its_owner_is_done_for_a_member
        a_toggle_that_left_its_member_behind_is_not_done
        a_known_number_the_host_refuses_proves_no_move
        another_orgs_refused_repo_holds_back_no_move
        a_number_hidden_from_a_members_limited_token_only_warns
        a_number_hidden_from_its_owners_limited_token_proves_no_move
        an_org_moved_by_its_owner_is_done_for_a_member
        an_org_moved_by_its_owner_is_done_for_who_holds_no_credential
        a_renamed_org_whose_old_name_is_taken_is_done
        a_move_that_left_a_known_repo_behind_is_not_done
        a_repo_hidden_in_an_extra_account_is_never_called_deleted
        another_persons_org_keeps_no_link_of_his_own
        an_account_its_org_no_longer_lists_is_let_go_beside_a_hiding_one
        an_account_its_repo_states_is_let_go_beside_a_hiding_one
        a_release_leaves_a_project_of_the_same_name_alone
        a_repo_naming_another_org_lets_go_of_its_account
        a_silence_about_the_credential_is_heard_once
        a_listing_by_a_host_without_roles_removes_nothing
        a_listing_whose_owner_is_refused_removes_nothing
        a_listing_whose_owner_is_silent_removes_nothing
        an_account_listed_whole_is_believed_beside_one_that_may_hide
        a_link_kept_for_a_hidden_repo_says_so_where_an_org_goes
        a_repo_named_like_a_hidden_one_is_told_why_it_gets_no_link
        a_home_asked_for_in_an_owned_account_is_named_with_its_repo
        an_org_move_is_never_carried_from_a_listing_that_may_hide_repos
        a_run_that_lost_its_credential_names_each_account_once
        repos_never_calls_a_listing_that_may_hide_repos_complete
        owning_an_account_whose_listing_may_hide_repos_confirms_nothing
        a_copy_in_an_owned_account_names_no_org
        repos_finds_its_accounts_whatever_their_case
        owning_an_account_a_suborg_entry_lists_holds_it_for_nobody
        an_account_held_for_the_layout_alone_is_said_once
        repos_lists_a_private_repo_only_with_a_credential_and_marks_it_not_visible
        repos_finds_an_org_by_name_in_the_root
        init_records_the_laid_out_tip_as_applied_and_prints_it
        only_naula_org_commit_writes_the_trailer
        new_in_a_suborg_commits_its_id_to_members
        new_names_what_it_made_when_the_members_commit_fails
        a_settled_sync_asks_a_host_each_question_once
        a_dry_run_asks_a_host_nothing_twice
        a_real_sync_asks_again_around_a_write
        a_repo_listed_in_part_is_looked_up
        a_push_looks_its_home_up_again_right_before_it
        ci_and_check_name_what_a_waiting_org_move_would_move
        a_sync_by_the_old_name_follows_the_rename_it_carries
        an_accepted_toggle_keeps_the_moved_repos_held
        an_accepted_account_holds_only_its_own_suborg
        a_dropped_suborg_drops_its_accepted_account
        an_unsigned_change_of_a_suborg_account_waits
        owning_a_suborg_account_alone_never_holds_it
        accepting_an_unrelated_change_holds_no_suborg_account
        the_wait_names_every_suborg_account_a_change_adds
        a_spent_budget_is_unheard_and_asked_nothing_more
        new_in_a_suborg_commits_members_unsigned_while_no_signer_is_listed
        new_refuses_an_unsignable_members_commit_before_creating_anything
        sync_adds_a_repo_found_in_the_suborgs_own_account_to_members
        a_scheduled_sync_never_signs_or_commits
        writes_target_only_homes_admitted_under_the_applied_state
        create_into_a_parent_placement_needs_no_acceptance
        check_takes_a_members_suborg_naming_and_its_shared_names
        a_rules_change_is_gated_and_local
        the_gate_judges_a_suborg_declared_by_its_own_repo
        a_declaring_repo_without_a_checkout_is_still_judged
        an_unfetchable_declaring_repo_refuses_the_run
        the_secrets_place_is_private
        adopt_in_a_suborg_commits_its_id_to_members
        two_homes_of_one_true_version_in_a_shared_account_are_one_repo_never_contested
        a_member_of_a_parent_placed_suborg_is_laid_out_in_its_folder
        a_pending_org_with_projects_and_naming_is_laid_out
        an_unsigned_hold_never_widens_the_push_half
        new_refuses_while_its_org_change_waits
        a_members_change_never_moves_a_served_repo
        an_aliased_root_never_re_trusts_a_pending_change
        an_unreadable_applied_state_refuses
        a_members_commit_signs_only_the_id
        a_tip_moving_after_the_gate_is_never_applied_unjudged
        a_members_id_two_repos_share_is_contested_in_check
        a_relative_secrets_place_is_refused
        accept_org_names_the_applied_org
        a_root_reached_by_another_spelling_keeps_its_applied_state
        hold_trusts_only_the_org_it_adds
        a_missing_applied_state_refuses_and_removes_nothing
        the_true_tip_must_be_on_the_fetched_working_branch
        init_through_an_alias_records_the_root_it_made a_rewritten_declaring_history_is_named_rewritten
        sync_notes_a_misplaced_member
        a_change_merged_on_the_website_waits_for_acceptance
        a_toggle_moves_only_the_suborgs_members_out_of_the_parent
        an_org_move_refuses_while_a_moving_repo_is_reached_by_a_literal
        an_unaccepted_rename_keeps_defaulted_accounts_where_they_are_served
        a_recorded_acceptance_never_covers_an_account_change
        a_stated_account_does_not_follow_the_org_name
        an_org_change_moves_the_repos_of_its_second_account_on_one_host
        a_rename_moved_by_hand_waits_even_once_the_hosts_match
        an_org_move_reads_the_workflows_of_a_repo_the_root_never_laid_out
        an_org_move_refuses_while_a_moving_repos_workflows_cannot_be_read
        an_account_acceptance_opens_only_a_change_naming_every_account_it_moves_into
        a_failed_listing_of_a_moving_account_refuses_the_move
        a_journalled_move_stops_when_the_true_tip_no_longer_asks_for_it
        an_org_change_beyond_the_move_limit_refuses_before_any_write
        an_org_rename_moves_nothing_but_its_link
        an_org_move_reads_the_workflows_of_every_branch_and_tag
        stamp_prints_the_coordinates_a_release_takes
        stamp_refuses_an_unadopted_checkout_and_an_unresolvable_home
        first_contact_takes_the_id_as_the_first_parent_root
        sync_holds_an_id_two_repos_of_one_account_serve_and_lays_out_the_rest
        sync_keeps_the_checkout_of_a_deleted_repo_and_passes
        sync_fails_for_a_missing_repo_its_account_does_not_confirm_gone
        sync_finds_the_serving_home_of_a_pre_naula_checkout_whose_file_states_no_homes
        sync_refuses_a_pre_naula_checkout_two_held_accounts_serve
        sync_refuses_a_pre_naula_checkout_served_outside_its_placement
        sync_finds_a_pre_naula_checkout_only_once_every_account_answers
        sync_refuses_a_pre_naula_checkout_whose_copy_sits_in_the_parent_orgs_account
        sync_never_calls_an_org_it_could_not_read_unheld
        sync_refuses_a_pre_naula_checkout_whose_placement_is_unheard
        sync_refuses_to_serve_a_pre_naula_checkout_from_an_unaccepted_account
        sync_serves_a_pre_naula_checkout_from_an_account_accepted_for_the_run
        sync_searches_an_account_by_its_listing_from_the_second_checkout_on
        sync_searches_by_name_where_a_listing_may_hide_repos
        sync_finds_a_copy_by_an_accounts_listing
        a_write_is_never_decided_from_a_kept_listing
        sync_reads_an_accounts_org_once_for_all_its_checkouts
        sync_names_the_accounts_searched_for_a_pre_naula_checkout_found_nowhere
        new_makes_a_private_repo_in_a_public_org_and_nothing_widens)
    add_test(NAME cli/${name} COMMAND cli_test ${name})
    set_tests_properties(cli/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()
# Each lays a root out several times, once for every place a run can be killed at that it takes.
set(NAULA_KILL_TESTS cli/a_move_killed_before_its_worktrees_are_mended_is_finished_by_the_next_run
    cli/a_move_killed_after_any_change_is_finished_by_the_next_run)
foreach(part RANGE 1 4)
    list(APPEND NAULA_KILL_TESTS cli/a_hold_killed_after_any_change_is_finished_by_the_next_run_${part}
        cli/a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_${part})
endforeach()
set_tests_properties(${NAULA_KILL_TESTS} PROPERTIES TIMEOUT 900)

# A root as a person has it before the first run, laid out and held against what it held.
add_executable(root_shape_test root_shape_test.c cli_fixture.c)
add_dependencies(root_shape_test naula_cli_test)
target_include_directories(root_shape_test PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(root_shape_test PRIVATE naula_git naula naula_allocator)
target_compile_definitions(root_shape_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}/shape" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(root_shape_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(root_shape_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/shape")
add_test(NAME root_shape_test COMMAND root_shape_test)
set_tests_properties(root_shape_test PROPERTIES TIMEOUT 1800 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")

# What an address may be believed for, one case to a test, in case folders of their own.
set(NAULA_ADDRESS_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/address")
file(MAKE_DIRECTORY "${NAULA_ADDRESS_SCRATCH}")
add_executable(address_test address_test.c cli_fixture.c)
add_dependencies(address_test naula_cli_test)
target_include_directories(address_test PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(address_test PRIVATE naula_git naula naula_allocator)
target_compile_definitions(address_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_ADDRESS_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(address_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(address_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
foreach(name IN ITEMS a_pin_comes_from_an_address_and_no_host_is_asked a_mirror_that_lacks_the_pin_is_passed_over
        a_pin_no_address_has_is_refused a_pin_of_a_renamed_repo_is_found_by_its_number
        a_new_owner_of_a_deleted_name_is_never_followed two_addresses_that_agree_are_no_proof
        an_address_without_a_number_waits_for_a_yes a_yes_covers_one_commit_and_no_other
        a_number_that_answers_another_address_is_followed another_repo_at_the_written_address_is_an_error
        a_private_repos_address_never_enters_a_public_file a_public_repo_of_an_unknown_home_is_only_warned
        the_old_form_is_refused_in_a_repos_own_file the_old_form_is_read_in_a_past_commit
        an_address_that_hides_something_never_reaches_git every_number_is_asked_for_its_address
        a_number_that_is_silent_leaves_the_old_form_whole addresses_alone_pass_the_check_while_one_serves_the_pin
        a_private_home_is_never_offered add_and_adopt_write_and_read_the_present_form_only
        what_was_checked_is_what_is_checked_out a_strangers_commit_is_an_error_where_the_number_answers
        a_pin_no_host_answers_for_is_said_to_be_unchecked every_writer_asks_whether_a_url_is_private
        a_private_repos_new_name_is_never_printed one_public_home_makes_the_repo_public
        a_private_address_is_found_without_its_number a_repo_the_credential_does_not_see_is_said_to_be_unchecked
        one_home_is_listed_once a_number_that_moves_to_an_address_listed_already_leaves_one_entry
        offline_reaches_no_address a_pin_every_address_denies_is_an_error
        a_commit_of_another_repo_is_refused_from_any_address a_yes_takes_only_a_later_commit_of_the_repo
        a_yes_without_a_use_refuses_the_rest a_silent_address_leaves_the_update_open
        a_number_of_a_provider_naula_lacks_confirms_nothing a_domain_is_no_address_alone
        the_newest_commit_is_that_of_the_development_branch the_place_pushed_to_tells_whether_the_repo_is_public a_checkout_at_another_commit_is_not_taken_for_the_pin
        no_refusal_tells_a_private_repos_new_name a_repo_no_provider_was_asked_of_is_only_warned
        a_private_repos_second_home_is_never_named a_private_repos_silent_second_home_is_never_named a_private_repos_failed_run_is_told_without_its_address
        a_stamp_never_names_a_private_second_home two_repos_of_one_private_account_are_told_without_it
        what_a_home_refused_is_said_of_an_unchecked_pin a_rewritten_dependency_holds_up_no_other
        a_folder_made_in_between_is_never_taken_away files_a_dependency_brought_along_are_left_alone an_ssh_url_dependency_never_reaches_git)
    add_test(NAME address/${name} COMMAND address_test ${name})
    set_tests_properties(address/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()

# naula status, by its functions and as the program, in case folders of its own.
set(NAULA_STATUS_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/status")
file(MAKE_DIRECTORY "${NAULA_STATUS_SCRATCH}")
add_executable(status_command_test status_command_test.c cli_fixture.c)
add_dependencies(status_command_test naula_cli_test)
target_include_directories(status_command_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(status_command_test PRIVATE naula_cli_testing naula_allocator)
target_compile_definitions(status_command_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_STATUS_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(status_command_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(status_command_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()

# The commit index against plain git, in a case folder of its own.
set(NAULA_INDEX_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/index")
file(MAKE_DIRECTORY "${NAULA_INDEX_SCRATCH}")
add_executable(commit_index_test commit_index_test.c cli_fixture.c)
add_dependencies(commit_index_test naula_cli_test)
target_include_directories(commit_index_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(commit_index_test PRIVATE naula_cli_testing naula_allocator)
target_compile_definitions(commit_index_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_INDEX_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(commit_index_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(commit_index_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
add_test(NAME commit_index_test COMMAND commit_index_test)
set_tests_properties(commit_index_test PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")

add_executable(test_forge_checks_test test_forge_checks_test.c)
target_include_directories(test_forge_checks_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(test_forge_checks_test PRIVATE naula_cli_testing naula_allocator)
target_compile_definitions(test_forge_checks_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")
naula_strict_warnings(test_forge_checks_test)
add_test(NAME test_forge_checks_test COMMAND test_forge_checks_test)
set_tests_properties(test_forge_checks_test PROPERTIES TIMEOUT 60
    ENVIRONMENT "NAULA_TEST_FORGE=${CMAKE_CURRENT_BINARY_DIR}/checks_forge.json")

add_executable(status_judge_test status_judge_test.c)
target_include_directories(status_judge_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(status_judge_test PRIVATE naula_cli_testing naula_allocator)
naula_strict_warnings(status_judge_test)
add_test(NAME status_judge_test COMMAND status_judge_test)
set_tests_properties(status_judge_test PROPERTIES TIMEOUT 60)

# Every case of the driver, read from its own table so none is left out.
file(STRINGS status_command_test.c status_cases REGEX "^    CASE\\(")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS status_command_test.c)
foreach(line IN LISTS status_cases)
    string(REGEX REPLACE "^    CASE\\((.*)\\).*$" "\\1" name "${line}")
    add_test(NAME status/${name} COMMAND status_command_test ${name})
    set_tests_properties(status/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()

# ci.json, by its reader and by its schema.
add_executable(ci_file_test ci_file_test.c ${PROJECT_SOURCE_DIR}/test/schema_json.c ${PROJECT_SOURCE_DIR}/test/schema_pattern.c
    ${PROJECT_SOURCE_DIR}/test/schema_validate.c)
target_include_directories(ci_file_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(ci_file_test PRIVATE naula_cli_testing naula_allocator_counting)
target_compile_definitions(ci_file_test PRIVATE NAULA_CI_SCHEMA="${PROJECT_SOURCE_DIR}/schema/ci.schema.json"
    NAULA_CI_DOCUMENTS="${PROJECT_SOURCE_DIR}/test/fixtures/ci-file/documents.json")
naula_strict_warnings(ci_file_test)
add_test(NAME ci_file_test COMMAND ci_file_test)
set_tests_properties(ci_file_test PROPERTIES TIMEOUT 60)
add_executable(ci_shared_test ci_shared_test.c ${PROJECT_SOURCE_DIR}/test/schema_json.c ${PROJECT_SOURCE_DIR}/test/schema_pattern.c
    ${PROJECT_SOURCE_DIR}/test/schema_validate.c)
target_include_directories(ci_shared_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(ci_shared_test PRIVATE naula_cli_testing naula_allocator_counting)
target_compile_definitions(ci_shared_test PRIVATE NAULA_CI_SHARED_SCHEMA="${PROJECT_SOURCE_DIR}/schema/ci-shared.schema.json"
    NAULA_CI_SHARED_DOCUMENTS="${PROJECT_SOURCE_DIR}/test/fixtures/ci-file/shared-documents.json")
naula_strict_warnings(ci_shared_test)
add_test(NAME ci_shared_test COMMAND ci_shared_test)
set_tests_properties(ci_shared_test PROPERTIES TIMEOUT 60)

# The tools a job names, served by the test itself and placed in the test's own process.
set(NAULA_TOOLS_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/ci_tools")
file(MAKE_DIRECTORY "${NAULA_TOOLS_SCRATCH}")
add_executable(ci_tools_test ci_tools_test.c cli_fixture.c ${PROJECT_SOURCE_DIR}/test/http_fixture.c)
add_dependencies(ci_tools_test naula_cli_test)
target_include_directories(ci_tools_test PRIVATE ${PROJECT_SOURCE_DIR}/test ${download_SOURCE_DIR}/src)
target_link_libraries(ci_tools_test PRIVATE naula_test_hooks naula_cli_testing naula_allocator $<$<PLATFORM_ID:Windows>:ws2_32>)
target_compile_definitions(ci_tools_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_TOOLS_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(ci_tools_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(ci_tools_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
add_test(NAME ci_tools_test COMMAND ci_tools_test)
set_tests_properties(ci_tools_test PROPERTIES TIMEOUT 120
    ENVIRONMENT "${NAULA_CLI_ENVIRONMENT};NAULA_CACHE=${NAULA_TOOLS_SCRATCH}/c0/cache;NAULA_TEST_TOOL_PINS=${NAULA_TOOLS_SCRATCH}/c0/pins.txt")

# naula's reading of ignore files, held against git's own.
add_executable(folder_scan_test folder_scan_test.c)
target_include_directories(folder_scan_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(folder_scan_test PRIVATE naula_test_hooks naula_cli_testing naula_allocator_counting)
target_compile_definitions(folder_scan_test PRIVATE
    NAULA_SCAN_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}/folder_scan" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(folder_scan_test)
add_test(NAME folder_scan_test COMMAND folder_scan_test)
set_tests_properties(folder_scan_test PROPERTIES TIMEOUT 300)

# naula ci as the program, in case folders of its own.
set(NAULA_CI_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/ci")
file(MAKE_DIRECTORY "${NAULA_CI_SCRATCH}")
add_executable(ci_tool EXCLUDE_FROM_ALL ci_tool.c)
naula_strict_warnings(ci_tool)
add_executable(ci_command_test ci_command_test.c cli_fixture.c)
add_dependencies(ci_command_test naula_cli_test ci_tool)
target_include_directories(ci_command_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(ci_command_test PRIVATE naula_cli_testing naula_allocator)
target_compile_definitions(ci_command_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_CI_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}" NAULA_CI_TOOL="$<TARGET_FILE:ci_tool>"
    NAULA_PROGRAM_SUFFIX="${CMAKE_EXECUTABLE_SUFFIX}")
naula_strict_warnings(ci_command_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(ci_command_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
file(STRINGS ci_command_test.c ci_cases REGEX "^    CASE\\(")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ci_command_test.c)
foreach(line IN LISTS ci_cases)
    string(REGEX REPLACE "^    CASE\\((.*)\\).*$" "\\1" name "${line}")
    if((WIN32 AND name MATCHES "^posix_") OR (NOT WIN32 AND name MATCHES "^windows_"))
        continue()
    endif()
    add_test(NAME ci/${name} COMMAND ci_command_test ${name})
    set_tests_properties(ci/${name} PROPERTIES TIMEOUT 120 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()

# naula ci commit as the program, against bare repos and a server in case folders of its own.
set(NAULA_CI_COMMIT_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/ci_commit")
file(MAKE_DIRECTORY "${NAULA_CI_COMMIT_SCRATCH}")
add_executable(ci_commit_test ci_commit_test.c cli_fixture.c ${PROJECT_SOURCE_DIR}/test/http_fixture.c)
add_dependencies(ci_commit_test naula_cli_test ci_tool)
target_include_directories(ci_commit_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(ci_commit_test PRIVATE naula_cli_testing naula_allocator $<$<PLATFORM_ID:Windows>:ws2_32>)
target_compile_definitions(ci_commit_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_CI_COMMIT_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}" NAULA_CI_TOOL="$<TARGET_FILE:ci_tool>")
naula_strict_warnings(ci_commit_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(ci_commit_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
file(STRINGS ci_commit_test.c ci_commit_cases REGEX "^    CASE\\(")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ci_commit_test.c)
foreach(line IN LISTS ci_commit_cases)
    string(REGEX REPLACE "^    CASE\\((.*)\\).*$" "\\1" name "${line}")
    add_test(NAME ci_commit/${name} COMMAND ci_commit_test ${name})
    set_tests_properties(ci_commit/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()

# naula ci promote as the program, against bare repos in case folders of its own.
set(NAULA_CI_PROMOTE_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/ci_promote")
file(MAKE_DIRECTORY "${NAULA_CI_PROMOTE_SCRATCH}")
add_executable(ci_promote_test ci_promote_test.c cli_fixture.c)
add_dependencies(ci_promote_test naula_cli_test)
target_include_directories(ci_promote_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(ci_promote_test PRIVATE naula_cli_testing naula_allocator)
target_compile_definitions(ci_promote_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_CI_PROMOTE_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(ci_promote_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(ci_promote_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
file(STRINGS ci_promote_test.c ci_promote_cases REGEX "^    CASE\\(")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ci_promote_test.c)
foreach(line IN LISTS ci_promote_cases)
    string(REGEX REPLACE "^    CASE\\((.*)\\).*$" "\\1" name "${line}")
    add_test(NAME ci_promote/${name} COMMAND ci_promote_test ${name})
    set_tests_properties(ci_promote/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()

# The files naula ci write makes for each git host.
set(NAULA_CI_HOST_FILES_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/ci_host_files")
file(MAKE_DIRECTORY "${NAULA_CI_HOST_FILES_SCRATCH}")
add_executable(ci_host_files_test ci_host_files_test.c cli_fixture.c)
add_dependencies(ci_host_files_test naula_cli_test)
target_include_directories(ci_host_files_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(ci_host_files_test PRIVATE naula_cli_testing naula_allocator)
target_compile_definitions(ci_host_files_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_CI_HOST_FILES_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}" NAULA_CI_GITHUB_FIXTURES="${PROJECT_SOURCE_DIR}/test/fixtures/ci-github")
naula_strict_warnings(ci_host_files_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(ci_host_files_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
file(STRINGS ci_host_files_test.c ci_host_files_cases REGEX "^    CASE\\(")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ci_host_files_test.c)
foreach(line IN LISTS ci_host_files_cases)
    string(REGEX REPLACE "^    CASE\\((.*)\\).*$" "\\1" name "${line}")
    add_test(NAME ci_host_files/${name} COMMAND ci_host_files_test ${name})
    set_tests_properties(ci_host_files/${name} PROPERTIES TIMEOUT 120 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()

# The step of the made GitHub file that fetches naula, in both shapes a repo.json may name the sibling.
find_program(NAULA_BASH bash)
find_program(NAULA_JQ jq)
if(UNIX AND NAULA_BASH AND NAULA_JQ)
    set(NAULA_SIBLING_BY_NUMBER "\"github:7\"")
    set(NAULA_SIBLING_BY_ADDRESS "{\"url\":\"https://git.example.org/sibling.git\",\"number\":\"github:7\"}")
    foreach(shape NUMBER ADDRESS)
        string(TOLOWER "${shape}" name)
        add_test(NAME ci_github_fetch/by_${name} COMMAND "${CMAKE_COMMAND}" "-DAT=${NAULA_SIBLING_BY_${shape}}"
            "-DFILE=${PROJECT_SOURCE_DIR}/test/fixtures/ci-github/naula-numbers.yml" "-DBASH_PROGRAM=${NAULA_BASH}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/ci_github_fetch/${name}" -P "${CMAKE_CURRENT_SOURCE_DIR}/ci_github_fetch.cmake")
        set_tests_properties(ci_github_fetch/by_${name} PROPERTIES TIMEOUT 60)
    endforeach()
endif()

add_executable(home_url_test home_url_test.c)
target_include_directories(home_url_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(home_url_test PRIVATE naula_cli_testing naula_allocator)
naula_strict_warnings(home_url_test)
add_test(NAME home_url_test COMMAND home_url_test)
set_tests_properties(home_url_test PROPERTIES TIMEOUT 60)

# naula update --chain, as the program, in case folders of its own.
set(NAULA_CHAIN_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/chain")
file(MAKE_DIRECTORY "${NAULA_CHAIN_SCRATCH}")
add_executable(prepared_update EXCLUDE_FROM_ALL prepared_update.c)
target_link_libraries(prepared_update PRIVATE naula_cli_testing naula_allocator)
naula_strict_warnings(prepared_update)
add_executable(chain_command_test chain_command_test.c chain_fixture.c cli_fixture.c redirecting_home.c
    ${PROJECT_SOURCE_DIR}/test/http_fixture.c)
add_dependencies(chain_command_test naula_cli_test prepared_update)
target_include_directories(chain_command_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(chain_command_test PRIVATE naula_cli_testing naula_allocator)
if(WIN32)
    target_link_libraries(chain_command_test PRIVATE ws2_32)
endif()
target_compile_definitions(chain_command_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_PREPARED_UPDATE="$<TARGET_FILE:prepared_update>"
    NAULA_TEST_SCRATCH="${NAULA_CHAIN_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(chain_command_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(chain_command_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
file(STRINGS chain_command_test.c chain_cases REGEX "^    CASE\\(")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS chain_command_test.c)
foreach(line IN LISTS chain_cases)
    string(REGEX REPLACE "^    CASE\\((.*)\\).*$" "\\1" name "${line}")
    add_test(NAME chain/${name} COMMAND chain_command_test ${name})
    set_tests_properties(chain/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()

# The same with --land, against a forge that takes pushes to the branch it has checked out.
set(NAULA_LAND_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/land")
file(MAKE_DIRECTORY "${NAULA_LAND_SCRATCH}")
add_executable(chain_land_test chain_land_test.c chain_fixture.c cli_fixture.c)
add_dependencies(chain_land_test naula_cli_test)
target_include_directories(chain_land_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(chain_land_test PRIVATE naula_cli_testing naula_allocator)
target_compile_definitions(chain_land_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_LAND_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(chain_land_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(chain_land_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
file(STRINGS chain_land_test.c land_cases REGEX "^    CASE\\(")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS chain_land_test.c)
foreach(line IN LISTS land_cases)
    string(REGEX REPLACE "^    CASE\\((.*)\\).*$" "\\1" name "${line}")
    add_test(NAME land/${name} COMMAND chain_land_test ${name})
    set_tests_properties(land/${name} PROPERTIES TIMEOUT 600 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endforeach()

add_executable(fake_old_git fake_old_git.c)
set_target_properties(fake_old_git PROPERTIES OUTPUT_NAME git RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/old-git)
naula_strict_warnings(fake_old_git)

if(WIN32)
    add_executable(error_mode_git EXCLUDE_FROM_ALL error_mode_git.c)
    set_target_properties(error_mode_git PROPERTIES OUTPUT_NAME git RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/error-mode-git)
    naula_strict_warnings(error_mode_git)
    add_executable(error_mode_test error_mode_test.c)
    add_dependencies(error_mode_test error_mode_git naula_command git_remote_naula)
    target_include_directories(error_mode_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
    target_link_libraries(error_mode_test PRIVATE naula_git naula naula_allocator)
    target_compile_definitions(error_mode_test PRIVATE NAULA_COMMAND="$<TARGET_FILE:naula_command>"
        NAULA_HELPER="$<TARGET_FILE:git_remote_naula>" NAULA_FAKE_GIT_FOLDER="$<TARGET_FILE_DIR:error_mode_git>"
        NAULA_MODE_FILE="${CMAKE_CURRENT_BINARY_DIR}/error-mode.txt")
    naula_strict_warnings(error_mode_test)
    add_test(NAME error_mode_test COMMAND error_mode_test)
    set_tests_properties(error_mode_test PROPERTIES TIMEOUT 60 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endif()

function(naula_expect_exit name expected)
    cmake_parse_arguments(PARSE_ARGV 2 expect "" "HAS;HAS_ALSO;SEARCH_PATH" "ARGUMENTS")
    list(JOIN expect_ARGUMENTS "|" arguments)
    set(defines -DPROGRAM=$<TARGET_FILE:naula_command> -DARGUMENTS=${arguments} -DEXPECTED=${expected})
    foreach(member IN ITEMS HAS HAS_ALSO SEARCH_PATH)
        if(DEFINED expect_${member})
            list(APPEND defines "-D${member}=${expect_${member}}")
        endif()
    endforeach()
    add_test(NAME cli/${name} COMMAND ${CMAKE_COMMAND} ${defines} -P ${CMAKE_CURRENT_SOURCE_DIR}/expect_exit.cmake)
    set_tests_properties(cli/${name} PROPERTIES TIMEOUT 60 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
endfunction()

naula_expect_exit(check_takes_no_at 2 ARGUMENTS check --at forge:1 --repo ${CMAKE_CURRENT_BINARY_DIR}
    HAS "--at")
naula_expect_exit(an_old_git_is_refused_with_the_fix 1 ARGUMENTS check --repo ${CMAKE_CURRENT_BINARY_DIR}
    SEARCH_PATH $<TARGET_FILE_DIR:fake_old_git> HAS "git-too-old" HAS_ALSO "fix: install git 2.24 or newer")
naula_expect_exit(status_takes_no_fetch_yet 2 ARGUMENTS status --fetch HAS "does not take --fetch")
naula_expect_exit(no_command_is_a_usage_error 2)
naula_expect_exit(an_unknown_command_is_a_usage_error 2 ARGUMENTS rename HAS "is not a naula command")
naula_expect_exit(an_unknown_option_is_a_usage_error 2 ARGUMENTS check --no-such-option)
naula_expect_exit(resolve_needs_an_id 2 ARGUMENTS resolve forge:1)

# The remote helper's tests drive real git through the helper, with the same home and forge as the commands' tests.
add_subdirectory(${PROJECT_SOURCE_DIR}/test/helper ${CMAKE_CURRENT_BINARY_DIR}/../helper)

# The check's internals against a place that cannot be listed, which no fake forge case can make alone.
add_executable(check_working_branch_test check_working_branch_test.c)
target_include_directories(check_working_branch_test PRIVATE ${PROJECT_SOURCE_DIR}/src/cli ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(check_working_branch_test PRIVATE naula_cli_testing naula_allocator)
target_compile_definitions(check_working_branch_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}")
naula_strict_warnings(check_working_branch_test)
add_test(NAME check_working_branch_test COMMAND check_working_branch_test)
set_tests_properties(check_working_branch_test PROPERTIES TIMEOUT 120 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")

add_executable(workflow_triggers_test workflow_triggers_test.c)
target_include_directories(workflow_triggers_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(workflow_triggers_test PRIVATE naula_cli_testing naula_allocator)
naula_strict_warnings(workflow_triggers_test)
add_test(NAME workflow_triggers_test COMMAND workflow_triggers_test)
set_tests_properties(workflow_triggers_test PROPERTIES TIMEOUT 60)

add_executable(workflow_pattern_test workflow_pattern_test.c)
target_include_directories(workflow_pattern_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(workflow_pattern_test PRIVATE naula_cli_testing naula_allocator)
naula_strict_warnings(workflow_pattern_test)
add_test(NAME workflow_pattern_test COMMAND workflow_pattern_test)
set_tests_properties(workflow_pattern_test PROPERTIES TIMEOUT 60)

# The verdicts are read in the test's own process, so the forge and the cache sit where ctest can name them.
set(NAULA_VERDICT_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/verdict")
file(MAKE_DIRECTORY "${NAULA_VERDICT_SCRATCH}")
add_executable(commit_checks_test commit_checks_test.c cli_fixture.c)
add_dependencies(commit_checks_test naula_cli_test)
target_include_directories(commit_checks_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(commit_checks_test PRIVATE naula_cli_testing naula_allocator_counting)
target_compile_definitions(commit_checks_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_VERDICT_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(commit_checks_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(commit_checks_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
add_test(NAME commit_checks_test COMMAND commit_checks_test)
set_tests_properties(commit_checks_test PROPERTIES TIMEOUT 600
    ENVIRONMENT "${NAULA_CLI_ENVIRONMENT};NAULA_TEST_FORGE=${NAULA_VERDICT_SCRATCH}/c0/forge.json;NAULA_CACHE=${NAULA_VERDICT_SCRATCH}/c0/cache")

# The facts of a root's repos, gathered in the test's own process.
set(NAULA_FACTS_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/facts")
file(MAKE_DIRECTORY "${NAULA_FACTS_SCRATCH}")
add_executable(repo_facts_test repo_facts_test.c cli_fixture.c)
add_dependencies(repo_facts_test naula_cli_test)
target_include_directories(repo_facts_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(repo_facts_test PRIVATE naula_cli_testing naula_allocator_counting)
target_compile_definitions(repo_facts_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_FACTS_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(repo_facts_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(repo_facts_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
add_test(NAME repo_facts_test COMMAND repo_facts_test)
set_tests_properties(repo_facts_test PROPERTIES TIMEOUT 300
    ENVIRONMENT "${NAULA_CLI_ENVIRONMENT};NAULA_TEST_FORGE=${NAULA_FACTS_SCRATCH}/c0/forge.json;NAULA_TEST_FORGE_READS=${NAULA_FACTS_SCRATCH}/c0/reads.txt;NAULA_CACHE=${NAULA_FACTS_SCRATCH}/c0/cache;NAULA_SECRETS=${NAULA_FACTS_SCRATCH}/c0/secrets;NAULA_TEST_FORGE_TOKEN=fixture")

# What keeps a clone where it is, judged in the test's own process so each allocation can be made to fail.
set(NAULA_MOVING_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/moving")
file(MAKE_DIRECTORY "${NAULA_MOVING_SCRATCH}")
add_executable(worktrees_test worktrees_test.c cli_fixture.c)
add_dependencies(worktrees_test naula_cli_test)
target_include_directories(worktrees_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(worktrees_test PRIVATE naula_cli_testing naula_allocator_counting)
target_compile_definitions(worktrees_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
    NAULA_TEST_SCRATCH="${NAULA_MOVING_SCRATCH}" NAULA_CMAKE="${CMAKE_COMMAND}")
naula_strict_warnings(worktrees_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(worktrees_test PRIVATE -Wno-format-truncation -Wno-restrict)
endif()
add_test(NAME worktrees_test COMMAND worktrees_test)
set_tests_properties(worktrees_test PROPERTIES TIMEOUT 600 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")

add_executable(chain_order_test chain_order_test.c)
target_include_directories(chain_order_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(chain_order_test PRIVATE naula_cli_testing naula_allocator_counting)
naula_strict_warnings(chain_order_test)
add_test(NAME chain_order_test COMMAND chain_order_test)
set_tests_properties(chain_order_test PROPERTIES TIMEOUT 60)

add_executable(cli_text_test cli_text_test.c)
target_include_directories(cli_text_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(cli_text_test PRIVATE naula_cli_testing naula_allocator_counting)
naula_strict_warnings(cli_text_test)
add_test(NAME cli_text_test COMMAND cli_text_test)
set_tests_properties(cli_text_test PROPERTIES TIMEOUT 60)

add_executable(chain_decide_test chain_decide_test.c)
target_include_directories(chain_decide_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(chain_decide_test PRIVATE naula_cli_testing naula_allocator_counting)
naula_strict_warnings(chain_decide_test)
add_test(NAME chain_decide_test COMMAND chain_decide_test)
set_tests_properties(chain_decide_test PROPERTIES TIMEOUT 60)

add_executable(repo_file_edit_test repo_file_edit_test.c)
target_include_directories(repo_file_edit_test PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(repo_file_edit_test PRIVATE naula_cli_testing naula_allocator_counting)
naula_strict_warnings(repo_file_edit_test)
add_test(NAME repo_file_edit_test COMMAND repo_file_edit_test)
set_tests_properties(repo_file_edit_test PROPERTIES TIMEOUT 60)

list(TRANSFORM naula_run_platform_source PREPEND ${PROJECT_SOURCE_DIR}/ OUTPUT_VARIABLE facts_run_platform_source)
# Against the library with its test hooks, which send the provider for GitHub to the fixture.
add_executable(facts_test facts_test.c ${PROJECT_SOURCE_DIR}/test/fact_routes.c ${PROJECT_SOURCE_DIR}/test/http_fixture.c
    ${PROJECT_SOURCE_DIR}/test/schema_json.c ${PROJECT_SOURCE_DIR}/test/schema_pattern.c
    ${PROJECT_SOURCE_DIR}/test/schema_validate.c
    ${PROJECT_SOURCE_DIR}/src/cli/facts.c ${PROJECT_SOURCE_DIR}/src/cli/facts_form.c ${PROJECT_SOURCE_DIR}/src/cli/cli_text.c
    ${PROJECT_SOURCE_DIR}/src/cli/cli_common.c ${PROJECT_SOURCE_DIR}/src/git.c ${PROJECT_SOURCE_DIR}/src/run.c
    ${facts_run_platform_source})
target_include_directories(facts_test PRIVATE ${PROJECT_SOURCE_DIR}/src/cli ${PROJECT_SOURCE_DIR}/test
    ${download_SOURCE_DIR}/src)
target_link_libraries(facts_test PRIVATE naula_test_hooks naula_allocator_counting $<$<PLATFORM_ID:Windows>:ws2_32>)
target_compile_definitions(facts_test PRIVATE NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}"
    NAULA_FACTS_SCHEMA="${PROJECT_SOURCE_DIR}/schema/facts.schema.json")
naula_strict_warnings(facts_test)
add_test(NAME facts_test COMMAND facts_test)
set_tests_properties(facts_test PROPERTIES TIMEOUT 300)

add_executable(raw_printing_test raw_printing_test.c)
target_include_directories(raw_printing_test PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(raw_printing_test PRIVATE naula naula_allocator)
target_compile_definitions(raw_printing_test PRIVATE NAULA_SOURCE_FOLDER="${PROJECT_SOURCE_DIR}/src"
    NAULA_RAW_PRINTING_LIST="${CMAKE_CURRENT_SOURCE_DIR}/raw_printing.txt")
naula_strict_warnings(raw_printing_test)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(raw_printing_test PRIVATE -Wno-format-truncation)
endif()
add_test(NAME raw_printing_test COMMAND raw_printing_test)
set_tests_properties(raw_printing_test PROPERTIES TIMEOUT 60)

# The git.exe Git for Windows puts on the PATH only starts another one, which is nearly half of what a short git run takes,
# and a case starts hundreds. That one fails without its own sh, which the first puts on the PATH for it. CMake before 3.22
# does not know the property and leaves the PATH as it is.
if(WIN32)
    execute_process(COMMAND git --exec-path OUTPUT_VARIABLE git_core OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    get_filename_component(git_folder "${git_core}/../../bin" ABSOLUTE)
    get_filename_component(shell_folder "${git_core}/../../../usr/bin" ABSOLUTE)
    if(git_core AND EXISTS "${git_folder}/git.exe" AND EXISTS "${shell_folder}/sh.exe")
        get_property(tests DIRECTORY PROPERTY TESTS)
        set_tests_properties(${tests} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${git_folder};PATH=path_list_append:${shell_folder}")
    endif()
    # A fetch that is stopped ends every process of git's, so these stop one the way it runs for a person.
    get_filename_component(persons_folder "${git_core}/../../../cmd" ABSOLUTE)
    if(git_core AND EXISTS "${persons_folder}/git.exe")
        set_tests_properties(cli/siblings_stops_a_fetch_past_its_byte_limit
            cli/siblings_removes_a_held_temporary_pack_of_a_stopped_fetch
            cli/siblings_keeps_a_temporary_pack_that_was_there_before_the_fetch
            cli/sync_reads_the_whole_history_where_the_commits_alone_are_too_slow PROPERTIES
            ENVIRONMENT_MODIFICATION "NAULA_TEST_PERSONS_GIT=set:${persons_folder}/git.exe;PATH=path_list_prepend:${persons_folder}")
    endif()
endif()

# What a command asks a person before it changes anything, and where the folder rules of a root put a repo.
foreach(suite IN ITEMS asking folders)
    add_executable(${suite}_test ${suite}_test.c cli_fixture.c)
    add_dependencies(${suite}_test naula_cli_test)
    target_include_directories(${suite}_test PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/test)
    target_link_libraries(${suite}_test PRIVATE naula_git naula naula_allocator)
    target_compile_definitions(${suite}_test PRIVATE NAULA_PROGRAM="$<TARGET_FILE:naula_cli_test>"
        NAULA_TEST_SCRATCH="${CMAKE_CURRENT_BINARY_DIR}/${suite}" NAULA_CMAKE="${CMAKE_COMMAND}")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${suite}")
    naula_strict_warnings(${suite}_test)
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        target_compile_options(${suite}_test PRIVATE -Wno-format-truncation -Wno-restrict)
    endif()
endforeach()
set(asking_cases init_lays_nothing_out sync_without_a_terminal_needs_yes a_no_changes_nothing
    a_yes_carries_out_what_was_shown nothing_to_change_asks_nothing hold_release_and_clone_ask_too
    the_size_of_the_clones_is_said_first
    a_long_run_says_how_far_it_is only_a_clear_yes_is_a_yes
    the_end_of_the_input_is_a_no
    a_preview_that_ends_in_a_refusal_still_asks
    a_link_alone_is_asked_about
    what_stays_is_said_once
    a_disk_changed_after_the_answer_stops_the_run
    a_repo_new_after_nothing_was_shown_stops_the_run
    a_host_changed_after_nothing_was_shown_is_not_written_to
    a_rules_file_edited_after_the_answer_is_never_replaced a_link_gone_after_the_answer_is_not_made_again_unsaid
    the_link_of_a_renamed_org_is_shown_before_it_goes a_no_says_what_the_run_before_it_left_was_finished)
set(folders_cases the_first_rule_that_answers_counts a_new_rule_moves_the_link_and_takes_the_empty_folder
    an_unread_fact_leaves_its_repo_alone a_repo_not_downloaded_is_left_out_and_never_removed
    a_folder_that_cannot_be_leaves_its_repo_alone_out a_repo_named_to_clone_is_cloned_where_its_rule_says
    a_new_repo_lies_where_its_rule_says what_was_shown_is_what_is_done where_names_the_rule_and_the_facts
    where_without_rules_names_the_orgs_folder organize_keeps_every_repo_where_it_lies
    organize_asks_before_it_writes organize_names_what_it_cannot_place organize_adds_what_is_new
    organize_says_nothing_of_an_archived_repo
    a_folder_too_long_for_a_disk_leaves_its_repo_alone_out
    a_folder_named_like_a_repo_leaves_that_repo_its_link
    a_new_repo_named_like_a_folder_of_links_is_left_out_alone
    a_repo_that_lost_its_link_is_not_said_to_keep_it
    a_checkout_whose_folder_cannot_be_stays_where_it_is
    a_repo_whose_place_is_taken_keeps_its_link
    an_unread_fact_of_a_download_leaves_its_repo_alone
    no_folder_is_asked_for_an_archived_repo
    organize_lists_no_repo_with_several_links
    organize_lists_a_live_repo_where_more_archived_lie)
foreach(suite IN ITEMS asking folders)
    foreach(name IN LISTS ${suite}_cases)
        add_test(NAME ${suite}/${name} COMMAND ${suite}_test ${name})
        set_tests_properties(${suite}/${name} PROPERTIES TIMEOUT 300 ENVIRONMENT "${NAULA_CLI_ENVIRONMENT}")
    endforeach()
endforeach()

foreach(name IN ITEMS folder_rules_test folder_lists_test)
    add_executable(${name} ${name}.c)
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/test)
    target_link_libraries(${name} PRIVATE naula_cli_testing naula_allocator_counting)
    naula_strict_warnings(${name})
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 60)
endforeach()
