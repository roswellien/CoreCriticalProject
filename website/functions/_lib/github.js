// Shared GitHub GraphQL helpers for report endpoints.

const DEFAULT_USER_AGENT = "Core-Critical-Crash-Report-Service";

export async function github(token, query, variables, userAgent = DEFAULT_USER_AGENT) {
    const response = await fetch("https://api.github.com/graphql", {
        method: "POST",
        headers: {
            authorization: `Bearer ${token}`,
            "content-type": "application/json",
            "user-agent": userAgent,
            "x-github-api-version": "2022-11-28",
        },
        body: JSON.stringify({ query, variables }),
    });
    const body = await response.json();
    if (!response.ok || body.errors?.length) {
        const detail =
            body.errors?.map((error) => error.message).join("; ") ||
            `GitHub returned HTTP ${response.status}.`;
        throw new Error(detail);
    }
    return body.data;
}

export async function reopenIfClosed(token, issue, userAgent = DEFAULT_USER_AGENT) {
    if (issue.state !== "CLOSED") return;
    await github(
        token,
        `mutation($issue:ID!) {
    updateIssue(input:{id:$issue, state:OPEN}) { issue { id state } }
  }`,
        { issue: issue.id },
        userAgent,
    );
}

export async function addIssueComment(token, issueId, body, userAgent = DEFAULT_USER_AGENT) {
    await github(
        token,
        `mutation($issue:ID!, $body:String!) {
    addComment(input:{subjectId:$issue, body:$body}) { commentEdge { node { id } } }
  }`,
        { issue: issueId, body },
        userAgent,
    );
}

export async function fetchOverflowIssue(
    token,
    owner,
    name,
    number,
    userAgent = DEFAULT_USER_AGENT,
) {
    const data = await github(
        token,
        `query($owner:String!, $name:String!, $number:Int!) {
    repository(owner:$owner, name:$name) { issue(number:$number) { id url state } }
  }`,
        { owner, name, number },
        userAgent,
    );
    return data.repository?.issue ?? null;
}
