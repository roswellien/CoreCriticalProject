// GitHub repository label lookups, issue/overflow submission, and Projects v2 board sync.

import { addIssueComment, fetchOverflowIssue, github, reopenIfClosed } from "../github.js";

const USER_AGENT = "Core-Critical-Player-Report-Service";

export async function lookupRepositoryAndLabels(config, category) {
    const data = await github(
        config.token,
        `query($owner:String!, $name:String!, $triage:String!, $area:String!, $categoryLabel:String!) {
  repository(owner:$owner, name:$name) {
    id
    triage: label(name:$triage) { id }
    area: label(name:$area) { id }
    category: label(name:$categoryLabel) { id }
  }
}`,
        {
            owner: config.owner,
            name: config.name,
            triage: "needs-triage",
            area: "area: launcher",
            categoryLabel: `report: ${category}`,
        },
        USER_AGENT,
    );
    const repository = data.repository;
    if (!repository?.id) {
        throw new Error("Configured GitHub repository could not be found.");
    }
    const labelIds = [repository.triage?.id, repository.area?.id, repository.category?.id].filter(
        Boolean,
    );
    return { repositoryId: repository.id, labelIds };
}

export async function createGitHubIssue(config, repositoryId, title, body, labelIds) {
    const variables = {
        repository: repositoryId,
        title,
        body,
        ...(labelIds.length > 0 ? { labelIds } : {}),
    };
    const data = await github(
        config.token,
        `mutation($repository:ID!, $title:String!, $body:String!, $labelIds:[ID!]) {
  createIssue(input:{repositoryId:$repository, title:$title, body:$body, labelIds:$labelIds}) {
    issue { id number url state }
  }
}`,
        variables,
        USER_AGENT,
    );
    const issue = data.createIssue?.issue;
    if (!issue?.id || !issue?.url) {
        throw new Error("GitHub did not return the created issue.");
    }
    return issue;
}

export async function addIssueToBacklogBoard(config, issueId) {
    const added = await github(
        config.token,
        `mutation($projectId:ID!, $contentId:ID!) {
  addProjectV2ItemById(input:{projectId:$projectId, contentId:$contentId}) {
    item { id }
  }
}`,
        { projectId: config.projectId, contentId: issueId },
        USER_AGENT,
    );
    const itemId = added.addProjectV2ItemById?.item?.id;
    if (!itemId) {
        throw new Error("GitHub did not return a project item ID.");
    }

    await github(
        config.token,
        `mutation($projectId:ID!, $itemId:ID!, $fieldId:ID!, $optionId:String!) {
  updateProjectV2ItemFieldValue(
    input:{
      projectId:$projectId,
      itemId:$itemId,
      fieldId:$fieldId,
      value:{singleSelectOptionId:$optionId}
    }
  ) {
    projectV2Item { id }
  }
}`,
        {
            projectId: config.projectId,
            itemId,
            fieldId: config.statusFieldId,
            optionId: config.backlogOptionId,
        },
        USER_AGENT,
    );
}

export async function submitOverflowComment(config, issueBody) {
    const overflowIssue = await fetchOverflowIssue(
        config.token,
        config.owner,
        config.name,
        config.overflowIssueNumber,
        USER_AGENT,
    );
    if (!overflowIssue) return { found: false };
    await reopenIfClosed(config.token, overflowIssue, USER_AGENT);
    await addIssueComment(config.token, overflowIssue.id, issueBody, USER_AGENT);
    return { found: true };
}
